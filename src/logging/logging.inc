// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------
//
// Every activity line is timestamped, redacted, kept in memory for the panel,
// and appended to <exeDir>\log\latest.log by a single writer thread, so no
// caller ever blocks on disk. The previous session's log is archived first.
//
// Levels are TRACE, DEBUG, INFO, WARN, ERROR and FATAL. The file can use the
// legacy "YYYY-MM-DD HH:MM:SS.mmm  <marker> message" shape or the structured
// shape (ISO 8601 time, level, marker, session, thread, module.function). The
// panel always keeps the legacy shape, so the UI reads exactly as before.

enum LogLevel
{
    kLogTrace = 0,
    kLogDebug = 1,
    kLogInfo  = 2,
    kLogWarn  = 3,
    kLogError = 4,
    kLogFatal = 5,
    kLogOff   = 6
};

static const wchar_t* const kLogLevelNames[] = {
    L"TRACE", L"DEBUG", L"INFO", L"WARN", L"ERROR", L"FATAL", L"OFF"
};

static constexpr unsigned long long kLogRotateBytesDefault = 10ull * 1024ull * 1024ull;
static unsigned long long g_logRotateBytes = kLogRotateBytesDefault;
static bool g_logSelfTest = false;
static constexpr size_t kLogQueueLimit = 8192;
static constexpr size_t kLogPanelLimit = 4000;
static constexpr int kLogKeepArchives = 5;

// Effective levels. Resolved once at startup by ResolveLogging().
static std::atomic<int> g_logLevelFile{kLogDebug};
static std::atomic<int> g_logLevelPanel{kLogInfo};
static std::atomic<bool> g_logStructured{true};
static std::wstring g_logLevelSource = L"default";
static std::wstring g_logPanelSource = L"default";
static std::wstring g_cliLogLevel;
static std::wstring g_cliPanelLogLevel;
static std::wstring g_cliLogFormat;

// Correlation identifiers.
static std::wstring g_logSessionId;
static std::mutex g_logRunMutex;
static std::wstring g_logRunId;
static std::atomic<unsigned> g_logRunCounter{0};
static std::atomic<unsigned> g_logOpCounter{0};
static thread_local std::wstring t_logModule = L"launcher";
static thread_local std::wstring t_logOpId;

// Counters used by the heartbeat and the final summary.
static std::atomic<long long> g_logWarnCount{0};
static std::atomic<long long> g_logErrorCount{0};
static std::atomic<long long> g_logDropped{0};
static std::atomic<long long> g_logWritten{0};
static std::atomic<size_t> g_logQueueDepth{0};
static ULONGLONG g_logSessionStart = 0;
static std::wstring g_logArchivedPath;

// Run and phase timing for the final summary.
static std::mutex g_logPhaseMutex;
static std::map<std::wstring, unsigned long long> g_logPhaseMs;
static ULONGLONG g_logRunStart = 0;
static ULONGLONG g_logPhaseStart = 0;
static std::wstring g_logPhaseName;
static std::wstring g_logRunOutcome = L"(no run)";
static std::atomic<int> g_logRunExitCode{0};

// Heartbeat bookkeeping, filled by the WireGuard handshake loop.
static ULONGLONG g_heartbeatLast = 0;
static ULONGLONG g_lastHandshakeTick = 0;
static long long g_lastTxBytes = -1;
static long long g_lastRxBytes = -1;
static int g_heartbeatStalled = 0;
static std::atomic<long long> g_pacRequestCount{0};

struct LogRecord
{
    std::wstring fileLine;
    std::wstring panelLine;
    int level = kLogInfo;
    bool console = false;
};

struct ParsedLogLine
{
    wchar_t marker = L'-';
    std::wstring body;
};

static void LogShutdown();
static void LogSessionHeader();
static std::atomic<bool> g_logShutdown{false};

static std::wstring LogTimestamp()
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[48]{};
    swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds);
    return buf;
}

static std::wstring RedactSecrets(const std::wstring& text)
{
    std::wstring out = text;

    // scheme://user:pass@host  ->  scheme://***@host
    size_t pos = 0;
    while ((pos = out.find(L"://", pos)) != std::wstring::npos) {
        size_t start = pos + 3;
        size_t end = out.find_first_of(L"/ \t\r\n\"'", start);
        if (end == std::wstring::npos)
            end = out.size();
        size_t at = out.find(L'@', start);
        if (at != std::wstring::npos && at < end) {
            size_t colon = out.find(L':', start);
            if (colon != std::wstring::npos && colon < at) {
                out.replace(start, at - start, L"***");
                pos = start + 3;
                continue;
            }
        }
        pos = end;
    }

    static const wchar_t* keys[] = {
        L"PrivateKey", L"PresharedKey", L"password", L"Password",
        L"passwd", L"token", L"Token", L"secret", L"Secret",
        L"Proxy-Authorization"
    };
    for (const wchar_t* key : keys) {
        std::wstring needle(key);
        size_t search = 0;
        while ((search = out.find(needle, search)) != std::wstring::npos) {
            size_t p = search + needle.size();
            while (p < out.size() &&
                   (out[p] == L' ' || out[p] == L'\t' || out[p] == L'"' || out[p] == L'\''))
                ++p;
            if (p >= out.size() || (out[p] != L'=' && out[p] != L':')) {
                search += needle.size();
                continue;
            }
            ++p;
            while (p < out.size() &&
                   (out[p] == L' ' || out[p] == L'\t' || out[p] == L'"' || out[p] == L'\''))
                ++p;
            size_t valueEnd = out.find_first_of(L"\r\n\"'", p);
            if (valueEnd == std::wstring::npos)
                valueEnd = out.size();
            if (valueEnd > p) {
                out.replace(p, valueEnd - p, L"***");
                search = p + 3;
            }
            else {
                search += needle.size();
            }
        }
    }
    return out;
}

// Moves the previous session's log aside before a new one starts. The archive
// keeps the old file's last-write time in its name, so the log folder reads like
// a session history. Returns the archive path, or empty when there was nothing
// to archive (or the rename failed).
static std::wstring ArchivePreviousLogLocked(const std::wstring& dir)
{
    const wchar_t* names[] = { L"latest.log", L"latest.txt" };
    for (const wchar_t* name : names) {
        std::wstring path = dir + L"\\" + name;
        DWORD attr = GetFileAttributesW(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
            continue;

        FILETIME writeTime{};
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
            // An empty log carries no history; just replace it.
            if (info.nFileSizeHigh == 0 && info.nFileSizeLow == 0) {
                DeleteFileW(path.c_str());
                continue;
            }
            writeTime = info.ftLastWriteTime;
        }
        else {
            SYSTEMTIME now{};
            GetLocalTime(&now);
            SystemTimeToFileTime(&now, &writeTime);
        }

        FILETIME localWrite{};
        FileTimeToLocalFileTime(&writeTime, &localWrite);
        SYSTEMTIME st{};
        FileTimeToSystemTime(&localWrite, &st);
        wchar_t stamp[48]{};
        swprintf_s(stamp, L"%04u-%02u-%02u_%02u-%02u-%02u",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                   st.wSecond);

        std::wstring archive = dir + L"\\" + stamp + L".log";
        for (int suffix = 2;
             GetFileAttributesW(archive.c_str()) != INVALID_FILE_ATTRIBUTES;
             ++suffix) {
            archive = dir + L"\\" + stamp + L"-" +
                      std::to_wstring(suffix) + L".log";
        }

        if (MoveFileExW(path.c_str(), archive.c_str(), MOVEFILE_COPY_ALLOWED))
            return archive;
        return L"";
    }
    return L"";
}

