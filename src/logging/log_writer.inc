// ---------------------------------------------------------------------------
// Log file, writer thread, rotation and fallback
// ---------------------------------------------------------------------------

static std::deque<LogRecord> g_logQueue;
static std::mutex g_logQueueMutex;
static std::condition_variable g_logQueueCv;
static std::thread g_logWriter;
static bool g_logStopRequested = false;
static ULONGLONG g_logRetryDeadline = 0;
static bool g_logFallbackLogged = false;
static unsigned long long g_logBytes = 0;
static std::once_flag g_logWriterOnce;
static std::mutex g_logCrashMutex;

static std::wstring LogDirectory()
{
    // Test hook: --self-test points this at a scratch folder.
    std::wstring override = GetEnv(L"LAUNCHER_LOG_DIR");
    if (!override.empty())
        return override;

    std::wstring dir = ExeDirectory();
    if (dir.empty())
        return L"";
    return dir + L"\\log";
}

static int LocalOffsetMinutes()
{
    SYSTEMTIME local{};
    SYSTEMTIME utc{};
    GetLocalTime(&local);
    GetSystemTime(&utc);

    FILETIME localFile{};
    FILETIME utcFile{};
    SystemTimeToFileTime(&local, &localFile);
    SystemTimeToFileTime(&utc, &utcFile);

    ULARGE_INTEGER localTicks{};
    ULARGE_INTEGER utcTicks{};
    localTicks.LowPart = localFile.dwLowDateTime;
    localTicks.HighPart = localFile.dwHighDateTime;
    utcTicks.LowPart = utcFile.dwLowDateTime;
    utcTicks.HighPart = utcFile.dwHighDateTime;

    long long diff = (long long)(localTicks.QuadPart - utcTicks.QuadPart);
    long long minutes = diff / 600000000LL;
    long long remainder = diff % 600000000LL;
    if (remainder >= 300000000LL)
        ++minutes;
    else if (remainder <= -300000000LL)
        --minutes;
    return (int)minutes;
}

static std::wstring IsoTimestamp()
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    int offset = LocalOffsetMinutes();
    int magnitude = offset < 0 ? -offset : offset;
    wchar_t buf[64]{};
    swprintf_s(buf, L"%04u-%02u-%02uT%02u:%02u:%02u.%03u%c%02d:%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds, offset < 0 ? L'-' : L'+',
               magnitude / 60, magnitude % 60);
    return buf;
}

static std::wstring MakeSessionId()
{
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    unsigned value = (unsigned)(counter.QuadPart ^ (counter.QuadPart >> 32)) ^
                     (GetCurrentProcessId() * 2654435761u);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%06x", value & 0xFFFFFFu);
    return buf;
}

static ParsedLogLine ParseLogLine(const std::wstring& text)
{
    ParsedLogLine parsed;
    size_t i = 0;
    while (i < text.size() && (text[i] == L' ' || text[i] == L'\t'))
        ++i;
    if (i < text.size()) {
        wchar_t c = text[i];
        if (c == L'>' || c == L'+' || c == L'!' || c == L'x' || c == L'|') {
            size_t j = i + 1;
            if (j < text.size() && text[j] == L' ')
                ++j;
            parsed.marker = c;
            parsed.body = text.substr(j);
            return parsed;
        }
        if (c == L'[') {
            parsed.marker = L'[';
            parsed.body = text;
            return parsed;
        }
    }
    parsed.marker = L'-';
    parsed.body = text;
    return parsed;
}

static int LevelForMarker(wchar_t marker)
{
    switch (marker) {
    case L'!': return kLogWarn;
    case L'x': return kLogError;
    case L'|': return kLogDebug;
    default:  return kLogInfo;
    }
}

static wchar_t MarkerForLevel(int level)
{
    switch (level) {
    case kLogTrace:
    case kLogDebug: return L'~';
    case kLogWarn:  return L'!';
    case kLogError:
    case kLogFatal: return L'x';
    default:        return L'>';
    }
}

static bool ConsoleAttached()
{
    static int cached = -1;
    if (cached < 0) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        cached = (out && out != INVALID_HANDLE_VALUE &&
                  GetConsoleMode(out, &mode)) ? 1 : 0;
    }
    return cached == 1;
}

static WORD LogLevelColor(int level)
{
    switch (level) {
    case kLogTrace: return FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    case kLogDebug: return FOREGROUND_INTENSITY;
    case kLogWarn:  return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    case kLogError:
    case kLogFatal: return FOREGROUND_RED | FOREGROUND_INTENSITY;
    default:        return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    }
}

static bool OpenLogFileLocked()
{
    std::wstring dir = LogDirectory();
    if (dir.empty())
        return false;

    CreateDirectoryW(dir.c_str(), nullptr);
    g_logPath = dir + L"\\latest.log";

    const bool firstOpen = !g_logFileReady;
    if (firstOpen) {
        g_logFileReady = true;
        g_logArchivedPath = ArchivePreviousLogLocked(dir);
    }

    g_logFile = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            firstOpen ? CREATE_ALWAYS : OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_logFile == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER size{};
    g_logBytes = GetFileSizeEx(g_logFile, &size)
                     ? (unsigned long long)size.QuadPart
                     : 0;

    // Preserved from the original logger: say where the previous session went.
    if (firstOpen && !g_logArchivedPath.empty()) {
        std::string note = WideToUtf8(LogTimestamp() +
                                      L"  Previous log archived as " +
                                      g_logArchivedPath + L"\r\n");
        DWORD written = 0;
        WriteFile(g_logFile, note.data(), (DWORD)note.size(), &written, nullptr);
        g_logBytes += written;
    }
    return true;
}

static void WriteLogFileRaw(const std::wstring& line)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;
    std::string utf8 = WideToUtf8(line + L"\r\n");
    DWORD written = 0;
    WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    g_logBytes += written;
}

static void PruneRotatedLogs(const std::wstring& dir)
{
    WIN32_FIND_DATAW data{};
    std::wstring pattern = dir + L"\\launcher-*.log";
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return;

    std::vector<std::wstring> names;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            names.push_back(data.cFileName);
    } while (FindNextFileW(find, &data));
    FindClose(find);

    std::sort(names.begin(), names.end());
    while ((int)names.size() > kLogKeepArchives) {
        std::wstring path = dir + L"\\" + names.front();
        DeleteFileW(path.c_str());
        names.erase(names.begin());
    }
}

static void RotateLogLocked()
{
    WriteLogFileRaw(LogTimestamp() + L"  > Log reached 10 MB; rotating.");
    if (g_logFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_logFile);
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }

    std::wstring dir = LogDirectory();
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[32]{};
    swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::wstring archive = dir + L"\\launcher-" + stamp + L".log";
    for (int suffix = 2;
         GetFileAttributesW(archive.c_str()) != INVALID_FILE_ATTRIBUTES;
         ++suffix) {
        archive = dir + L"\\launcher-" + stamp + L"-" +
                  std::to_wstring(suffix) + L".log";
    }

    MoveFileExW(g_logPath.c_str(), archive.c_str(), MOVEFILE_COPY_ALLOWED);
    if (OpenLogFileLocked())
        WriteLogFileRaw(LogTimestamp() + L"  > Log rotated to " + archive + L".");
    PruneRotatedLogs(dir);
}

static void EnqueueLogLocked(LogRecord&& record)
{
    if (g_logQueue.size() >= kLogQueueLimit) {
        bool evicted = false;
        if (record.level > kLogDebug) {
            for (auto it = g_logQueue.begin(); it != g_logQueue.end(); ++it) {
                if (it->level == kLogTrace) {
                    g_logQueue.erase(it);
                    evicted = true;
                    break;
                }
            }
            if (!evicted) {
                for (auto it = g_logQueue.begin(); it != g_logQueue.end(); ++it) {
                    if (it->level == kLogDebug) {
                        g_logQueue.erase(it);
                        evicted = true;
                        break;
                    }
                }
            }
        }
        if (!evicted) {
            g_logDropped.fetch_add(1);
            return;
        }
        g_logDropped.fetch_add(1);
    }
    g_logQueue.push_back(std::move(record));
    g_logQueueDepth.store(g_logQueue.size());
}

static void ReportLogFallback(DWORD error)
{
    if (g_logFallbackLogged)
        return;
    g_logFallbackLogged = true;

    std::wstring message = L"! Activity log is not writable (error " +
                           std::to_wstring(error) +
                           L"); falling back to the panel. Retrying every 30 s.";
    std::wstring line = LogTimestamp() + L"  " + message;

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_logLines.push_back(line);
        ++g_logEmitted;
        if (g_logLines.size() > kLogPanelLimit)
            g_logLines.erase(g_logLines.begin(),
                             g_logLines.begin() + (g_logLines.size() - kLogPanelLimit));
    }
    if (ConsoleAttached()) {
        std::string utf8 = WideToUtf8(line + L"\r\n");
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8.data(),
                  (DWORD)utf8.size(), &written, nullptr);
    }
    if (g_main)
        PostMessageW(g_main, WM_APP_LOG, 0, 0);
}

static void TryOpenLogFile()
{
    if (g_logFile != INVALID_HANDLE_VALUE)
        return;
    if (OpenLogFileLocked()) {
        g_logFallbackLogged = false;
        g_logRetryDeadline = 0;
        WriteLogFileRaw(LogTimestamp() + L"  + Activity log is writable again.");
        return;
    }
    g_logRetryDeadline = GetTickCount64() + 30000;
    ReportLogFallback(GetLastError());
}

static void ConsoleWriteRecord(const LogRecord& record)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE)
        return;

    CONSOLE_SCREEN_BUFFER_INFO info{};
    const bool restore = GetConsoleScreenBufferInfo(out, &info) != 0;
    if (restore)
        SetConsoleTextAttribute(out, LogLevelColor(record.level));

    std::string utf8 = WideToUtf8(record.panelLine + L"\r\n");
    DWORD written = 0;
    WriteFile(out, utf8.data(), (DWORD)utf8.size(), &written, nullptr);

    if (restore)
        SetConsoleTextAttribute(out, info.wAttributes);
}

static void WriteLogRecord(const LogRecord& record)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;
    if (g_logBytes >= g_logRotateBytes)
        RotateLogLocked();
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;

    std::string utf8 = WideToUtf8(record.fileLine + L"\r\n");
    DWORD written = 0;
    if (!WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr)) {
        DWORD error = GetLastError();
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
        g_logRetryDeadline = GetTickCount64() + 30000;
        ReportLogFallback(error);
        return;
    }
    g_logBytes += written;
    g_logWritten.fetch_add(1);
}

static void WriteLogBatch(std::deque<LogRecord>& batch)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        TryOpenLogFile();

    for (const LogRecord& record : batch) {
        if (record.console && ConsoleAttached())
            ConsoleWriteRecord(record);
        WriteLogRecord(record);
    }

    if (g_logFile != INVALID_HANDLE_VALUE)
        FlushFileBuffers(g_logFile);

    const long long dropped = g_logDropped.exchange(0);
    if (dropped > 0 && g_logFile != INVALID_HANDLE_VALUE) {
        WriteLogFileRaw(LogTimestamp() + L"  ! Log queue overflow: " +
                        std::to_wstring(dropped) + L" line(s) dropped.");
        FlushFileBuffers(g_logFile);
    }
}

static void LogWriterLoop()
{
    std::unique_lock<std::mutex> lock(g_logQueueMutex);
    for (;;) {
        if (g_logQueue.empty()) {
            if (g_logStopRequested)
                break;
            if (g_logRetryDeadline && GetTickCount64() >= g_logRetryDeadline) {
                lock.unlock();
                TryOpenLogFile();
                lock.lock();
                continue;
            }
            g_logQueueCv.wait_for(lock, std::chrono::milliseconds(250));
            continue;
        }

        std::deque<LogRecord> batch;
        batch.swap(g_logQueue);
        g_logQueueDepth.store(0);
        lock.unlock();
        WriteLogBatch(batch);
        lock.lock();
    }
}

static void StartLogWriter()
{
    std::call_once(g_logWriterOnce, []() {
        if (g_logSessionStart == 0)
            g_logSessionStart = GetTickCount64();
        if (g_logSessionId.empty())
            g_logSessionId = MakeSessionId();
        g_logWriter = std::thread(LogWriterLoop);
    });
}

static std::wstring FormatStructuredLine(int level, wchar_t marker,
                                         const std::wstring& body,
                                         const wchar_t* func)
{
    wchar_t tid[32]{};
    swprintf_s(tid, L"%lu", GetCurrentThreadId());

    std::wstring module = t_logModule.empty() ? L"launcher" : t_logModule;

    std::wstring line = IsoTimestamp();
    line += L" [";
    line += kLogLevelNames[level < 0 ? 0 : (level > kLogOff ? kLogOff : level)];
    line += L"] ";
    line += marker;
    line += L" [s=";
    line += g_logSessionId;
    line += L"] [tid=";
    line += tid;
    line += L"] [";
    line += module;
    line += L".";
    line += (func && *func) ? func : L"-";
    line += L"]";
    {
        std::lock_guard<std::mutex> lock(g_logRunMutex);
        if (!g_logRunId.empty()) {
            line += L" [run=";
            line += g_logRunId;
            line += L"]";
        }
    }
    if (!t_logOpId.empty()) {
        line += L" [op=";
        line += t_logOpId;
        line += L"]";
    }
    line += L" ";
    line += body;
    return line;
}

// Central emit. preserveFormat is true for the pre-existing EmitLog/EmitVerbose
// calls: their text already carries its own marker and must be written exactly
// as before. New calls pass the level and get the matching marker.
static void LogAt(int level, const wchar_t* func, const std::wstring& text,
                  bool preserveFormat)
{
    if (level < kLogTrace)
        level = kLogTrace;
    if (level > kLogOff)
        level = kLogOff;
    if (g_closing.load() && level < kLogFatal)
        return;
    if (g_logShutdown.load())
        return;

    StartLogWriter();

    const int fileLevel = g_logLevelFile.load();
    const bool toFile = fileLevel != kLogOff && level >= fileLevel;
    const bool toPanel = preserveFormat || level >= g_logLevelPanel.load();
    if (!toFile && !toPanel)
        return;

    const std::wstring redacted = RedactSecrets(text);

    ParsedLogLine parsed;
    std::wstring legacy;
    if (preserveFormat) {
        parsed = ParseLogLine(text);
        legacy = LogTimestamp() + L"  " + redacted;
    }
    else {
        parsed.marker = MarkerForLevel(level);
        parsed.body = redacted;
        legacy = LogTimestamp() + L"  " + std::wstring(1, parsed.marker) +
                 L" " + redacted;
    }

    if (level >= kLogError)
        g_logErrorCount.fetch_add(1);
    else if (level >= kLogWarn)
        g_logWarnCount.fetch_add(1);

    if (toPanel) {
        {
            std::lock_guard<std::mutex> lock(g_logMutex);
            g_logLines.push_back(legacy);
            ++g_logEmitted;
            if (g_logLines.size() > kLogPanelLimit)
                g_logLines.erase(g_logLines.begin(),
                                 g_logLines.begin() + (g_logLines.size() - kLogPanelLimit));
        }
        if (g_main)
            PostMessageW(g_main, WM_APP_LOG, 0, 0);
    }

    if (!toFile)
        return;

    LogRecord record;
    record.level = level;
    record.console = toFile;
    record.panelLine = legacy;
    record.fileLine = g_logStructured.load()
                          ? FormatStructuredLine(level, parsed.marker,
                                                 parsed.body, func)
                          : legacy;

    {
        std::lock_guard<std::mutex> lock(g_logQueueMutex);
        EnqueueLogLocked(std::move(record));
    }
    g_logQueueCv.notify_one();
}

static void LogMultiline(int level, const wchar_t* func, const std::wstring& text)
{
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find(L'\n', start);
        std::wstring line = text.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        LogAt(level, func, line, false);
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
}

static void EmitLogImpl(const std::wstring& text, const wchar_t* func)
{
    const ParsedLogLine parsed = ParseLogLine(text);
    LogAt(LevelForMarker(parsed.marker), func, text, true);
}

#define EmitLog(msg) EmitLogImpl((msg), __FUNCTIONW__)

// Verbose lines explain every decision, command and state change. They are
// written to the same activity log and are on unless settings.ini disables them.
static void EmitVerboseImpl(const std::wstring& text, const wchar_t* func)
{
    if (!g_verbose.load())
        return;
    EmitLogImpl(text, func);
}

#define EmitVerbose(msg) EmitVerboseImpl((msg), __FUNCTIONW__)

#define LOG_TRACE(msg) LogAt(kLogTrace, __FUNCTIONW__, (msg), false)
#define LOG_DEBUG(msg) LogAt(kLogDebug, __FUNCTIONW__, (msg), false)
#define LOG_INFO(msg)  LogAt(kLogInfo, __FUNCTIONW__, (msg), false)
#define LOG_WARN(msg)  LogAt(kLogWarn, __FUNCTIONW__, (msg), false)
#define LOG_ERROR(msg) LogAt(kLogError, __FUNCTIONW__, (msg), false)
#define LOG_FATAL(msg) LogAt(kLogFatal, __FUNCTIONW__, (msg), false)


static void EmitBusy(bool busy)
{
    EmitVerbose(busy ? L"> Busy state: on." : L"> Busy state: off.");
    if (!g_main || g_closing.load())
        return;
    PostMessageW(g_main, WM_APP_BUSY, busy ? 1 : 0, 0);
}

static void EmitStatus(const std::wstring& text)
{
    if (!text.empty())
        EmitVerbose(L"> Status: " + text);
    if (!g_main || g_closing.load())
        return;
    auto* payload = new std::wstring(text);
    if (!PostMessageW(g_main, WM_APP_STATUS, 0, (LPARAM)payload))
        delete payload;
}

static void EmitIp(const std::wstring& text)
{
    EmitVerbose(text.empty() ? L"> Public IP: (cleared)"
                             : L"> Public IP: " + text);
    if (!g_main || g_closing.load())
        return;
    auto* payload = new std::wstring(text);
    if (!PostMessageW(g_main, WM_APP_IP, 0, (LPARAM)payload))
        delete payload;
}

