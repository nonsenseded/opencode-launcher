// ---------------------------------------------------------------------------
// Log levels, correlation and diagnostics
// ---------------------------------------------------------------------------

static bool ParseLogLevelText(const std::wstring& text, int* level)
{
    if (text.empty())
        return false;
    if (_wcsicmp(text.c_str(), L"trace") == 0) { *level = kLogTrace; return true; }
    if (_wcsicmp(text.c_str(), L"debug") == 0) { *level = kLogDebug; return true; }
    if (_wcsicmp(text.c_str(), L"info") == 0)  { *level = kLogInfo;  return true; }
    if (_wcsicmp(text.c_str(), L"warn") == 0 ||
        _wcsicmp(text.c_str(), L"warning") == 0) { *level = kLogWarn; return true; }
    if (_wcsicmp(text.c_str(), L"error") == 0) { *level = kLogError; return true; }
    if (_wcsicmp(text.c_str(), L"fatal") == 0) { *level = kLogFatal; return true; }
    if (_wcsicmp(text.c_str(), L"off") == 0 ||
        _wcsicmp(text.c_str(), L"none") == 0)   { *level = kLogOff;   return true; }
    return false;
}

static std::wstring ReadIniString(const wchar_t* section, const wchar_t* key)
{
    std::wstring file = SettingsFile();
    if (file.empty())
        return L"";
    std::vector<wchar_t> buf(1024, L'\0');
    GetPrivateProfileStringW(section, key, L"", buf.data(), (DWORD)buf.size(),
                             file.c_str());
    return TrimSpaces(buf.data());
}

static void ParseLoggingArgs()
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg.rfind(L"--log-level=", 0) == 0)
            g_cliLogLevel = arg.substr(12);
        else if (arg == L"--log-level" && i + 1 < argc)
            g_cliLogLevel = argv[++i];
        else if (arg.rfind(L"--panel-log-level=", 0) == 0)
            g_cliPanelLogLevel = arg.substr(18);
        else if (arg == L"--panel-log-level" && i + 1 < argc)
            g_cliPanelLogLevel = argv[++i];
        else if (arg.rfind(L"--log-format=", 0) == 0)
            g_cliLogFormat = arg.substr(13);
        else if (arg == L"--log-format" && i + 1 < argc)
            g_cliLogFormat = argv[++i];
        else if (arg == L"--self-test")
            g_logSelfTest = true;
    }
    LocalFree(argv);
}

// Precedence for the file level: --log-level, LAUNCHER_LOG_LEVEL, settings
// [general] log_level, the existing verbose toggle, then the default.
static void ResolveLogging()
{
    int level = kLogDebug;
    std::wstring source = L"default (DEBUG)";

    if (ParseLogLevelText(g_cliLogLevel, &level)) {
        source = L"command line --log-level=" + g_cliLogLevel;
    }
    else {
        std::wstring env = TrimSpaces(GetEnv(L"LAUNCHER_LOG_LEVEL"));
        if (ParseLogLevelText(env, &level)) {
            source = L"environment LAUNCHER_LOG_LEVEL=" + env;
        }
        else {
            std::wstring ini = ReadIniString(L"general", L"log_level");
            if (ParseLogLevelText(ini, &level)) {
                source = L"settings [general] log_level=" + ini;
            }
            else if (g_verbose.load()) {
                level = kLogTrace;
                source = L"settings [general] verbose=true";
            }
        }
    }
    g_logLevelFile.store(level);
    g_logLevelSource = source;

    int panelLevel = kLogInfo;
    std::wstring panelSource = L"default (INFO)";
    if (ParseLogLevelText(g_cliPanelLogLevel, &panelLevel)) {
        panelSource = L"command line --panel-log-level=" + g_cliPanelLogLevel;
    }
    else {
        std::wstring ini = ReadIniString(L"general", L"panel_log_level");
        if (ParseLogLevelText(ini, &panelLevel)) {
            panelSource = L"settings [general] panel_log_level=" + ini;
        }
    }
    g_logLevelPanel.store(panelLevel);
    g_logPanelSource = panelSource;

    std::wstring format = g_cliLogFormat.empty()
                              ? ReadIniString(L"general", L"log_format")
                              : g_cliLogFormat;
    if (_wcsicmp(format.c_str(), L"legacy") == 0)
        g_logStructured.store(false);
    else
        g_logStructured.store(true);

    StartLogWriter();

    std::wstring rotateEnv = TrimSpaces(GetEnv(L"LAUNCHER_LOG_ROTATE_BYTES"));
    if (!rotateEnv.empty()) {
        unsigned long long value = _wcstoui64(rotateEnv.c_str(), nullptr, 10);
        if (value >= 1024)
            g_logRotateBytes = value;
    }

    EmitLog(L"> Log level: file=" + std::wstring(kLogLevelNames[level]) +
            L" (source: " + source + L"); panel=" +
            std::wstring(kLogLevelNames[panelLevel]) + L" (source: " +
            panelSource + L"); format=" +
            (g_logStructured.load() ? L"structured" : L"legacy") + L".");
}

static std::wstring NewOperationId(const wchar_t* prefix)
{
    wchar_t buf[32]{};
    swprintf_s(buf, L"%s-%u", prefix, ++g_logOpCounter);
    return buf;
}

struct LogModuleScope
{
    std::wstring previous;
    explicit LogModuleScope(const wchar_t* module) : previous(t_logModule)
    {
        t_logModule = module;
    }
    ~LogModuleScope() { t_logModule = previous; }
};

#define LOG_JOIN2(a, b) a##b
#define LOG_JOIN(a, b) LOG_JOIN2(a, b)
#define LOG_MODULE(name) LogModuleScope LOG_JOIN(_logModule_, __LINE__)(name)

struct LogOperationScope
{
    std::wstring id;
    std::wstring name;
    std::wstring previous;
    ULONGLONG start = 0;

    LogOperationScope(const wchar_t* opName, const wchar_t* func)
        : id(NewOperationId(L"op")), name(opName), previous(t_logOpId),
          start(GetTickCount64())
    {
        t_logOpId = id;
        LogAt(kLogDebug, func, L"begin " + name + L" (" + id + L")", false);
    }
    ~LogOperationScope()
    {
        LogAt(kLogDebug, L"~LogOperationScope",
              L"end " + name + L" (" + id + L") after " +
                  std::to_wstring(GetTickCount64() - start) + L" ms",
              false);
        t_logOpId = previous;
    }
};

#define LOG_OP(name) LogOperationScope LOG_JOIN(_logOp_, __LINE__)((name), __FUNCTIONW__)

static std::wstring LogBeginRun()
{
    const unsigned number = ++g_logRunCounter;
    wchar_t buf[32]{};
    swprintf_s(buf, L"r%u", number);

    {
        std::lock_guard<std::mutex> lock(g_logRunMutex);
        g_logRunId = buf;
    }
    g_logRunStart = GetTickCount64();
    g_logPhaseStart = g_logRunStart;
    g_logPhaseName = L"preflight";
    g_logRunOutcome = L"running";
    g_logRunExitCode.store(0);
    {
        std::lock_guard<std::mutex> lock(g_logPhaseMutex);
        g_logPhaseMs.clear();
    }
    LOG_INFO(L"Run " + std::wstring(buf) + L" started.");
    return buf;
}

static void LogEndRun(const std::wstring& outcome, int exitCode)
{
    g_logRunOutcome = outcome;
    g_logRunExitCode.store(exitCode);
    LOG_INFO(L"Run " + g_logRunId + L" finished: " +
             (outcome.empty() ? std::wstring(L"(no status)") : outcome) +
             L" (exit " + std::to_wstring(exitCode) + L").");
}

static void LogPhaseMark(const wchar_t* name)
{
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_logPhaseMutex);
    if (!g_logPhaseName.empty())
        g_logPhaseMs[g_logPhaseName] += now - g_logPhaseStart;
    g_logPhaseName = name;
    g_logPhaseStart = now;
}

static std::wstring FormatDuration(unsigned long long ms)
{
    wchar_t buf[64]{};
    if (ms < 1000)
        swprintf_s(buf, L"%llu ms", ms);
    else if (ms < 60000)
        swprintf_s(buf, L"%llu.%03llu s", ms / 1000, ms % 1000);
    else
        swprintf_s(buf, L"%llu m %llu.%03llu s", ms / 60000,
                   (ms % 60000) / 1000, ms % 1000);
    return buf;
}

static void LogFinalSummary(const wchar_t* reason, int exitCode)
{
    const ULONGLONG now = GetTickCount64();
    const unsigned long long runtime =
        (g_logSessionStart && now >= g_logSessionStart) ? now - g_logSessionStart : 0;

    std::wstring phases;
    {
        std::lock_guard<std::mutex> lock(g_logPhaseMutex);
        if (!g_logPhaseName.empty())
            g_logPhaseMs[g_logPhaseName] += now - g_logPhaseStart;
        for (const auto& entry : g_logPhaseMs) {
            if (!phases.empty())
                phases += L", ";
            phases += entry.first + L"=" + std::to_wstring(entry.second) + L" ms";
        }
    }

    unsigned long long logSize = 0;
    if (g_logFile != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(g_logFile, &size))
            logSize = (unsigned long long)size.QuadPart;
    }
    else {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!g_logPath.empty() &&
            GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &info))
            logSize = ((unsigned long long)info.nFileSizeHigh << 32) |
                      info.nFileSizeLow;
    }

    LogAt(kLogInfo, L"LogFinalSummary", L"===== Session summary =====", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Total runtime: " + FormatDuration(runtime) +
              L"; reason: " + reason + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Phases: " + (phases.empty() ? std::wstring(L"(none)") : phases) + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Lines: written=" + std::to_wstring(g_logWritten.load()) +
              L", warnings=" + std::to_wstring(g_logWarnCount.load()) +
              L", errors=" + std::to_wstring(g_logErrorCount.load()) +
              L", dropped=" + std::to_wstring(g_logDropped.load()) + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Run: " + (g_logRunId.empty() ? std::wstring(L"(none)") : g_logRunId) +
              L"; outcome: " + g_logRunOutcome + L"; exit code: " +
              std::to_wstring(exitCode) + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Final status: " + (g_statusText.empty() ? std::wstring(L"(empty)") : g_statusText) +
              L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Log file: " + (g_logPath.empty() ? std::wstring(L"(unavailable)") : g_logPath) +
              L" (" + std::to_wstring(logSize) + L" bytes).", false);
    LogAt(kLogInfo, L"LogFinalSummary", L"===== End of session =====", false);
}

// Crash path: bypass the queue and write straight to the handle. Used by the
// unhandled-exception filter, where the writer thread may already be gone.
static void LogEmergencyLine(int level, const std::wstring& text, const wchar_t* func)
{
    std::lock_guard<std::mutex> lock(g_logCrashMutex);

    std::wstring legacy = LogTimestamp() + L"  " +
                          std::wstring(1, MarkerForLevel(level)) + L" " +
                          RedactSecrets(text);
    {
        std::lock_guard<std::mutex> panelLock(g_logMutex);
        g_logLines.push_back(legacy);
        ++g_logEmitted;
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        std::wstring line = g_logStructured.load()
                                ? FormatStructuredLine(level, MarkerForLevel(level),
                                                       RedactSecrets(text), func)
                                : legacy;
        std::string utf8 = WideToUtf8(line + L"\r\n");
        DWORD written = 0;
        WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
        FlushFileBuffers(g_logFile);
    }
    if (ConsoleAttached()) {
        std::string utf8 = WideToUtf8(legacy + L"\r\n");
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8.data(),
                  (DWORD)utf8.size(), &written, nullptr);
    }
}

static void LogShutdown()
{
    static std::atomic<bool> done{false};
    bool expected = false;
    if (!done.compare_exchange_strong(expected, true))
        return;

    g_logShutdown.store(true);
    {
        std::lock_guard<std::mutex> lock(g_logQueueMutex);
        g_logStopRequested = true;
    }
    g_logQueueCv.notify_all();

    if (g_logWriter.joinable() &&
        g_logWriter.get_id() != std::this_thread::get_id())
        g_logWriter.join();

    if (g_logFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_logFile);
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
}

static LONG WINAPI LogUnhandledExceptionFilter(EXCEPTION_POINTERS* info)
{
    DWORD code = 0;
    void* address = nullptr;
    if (info && info->ExceptionRecord) {
        code = info->ExceptionRecord->ExceptionCode;
        address = info->ExceptionRecord->ExceptionAddress;
    }

    wchar_t buf[512]{};
    swprintf_s(buf, L"FATAL unhandled exception 0x%08lX at %p (thread %lu)",
               code, address, GetCurrentThreadId());
    LogEmergencyLine(kLogFatal, buf, L"LogUnhandledExceptionFilter");

    if (info && info->ExceptionRecord) {
        for (DWORD i = 0;
             i < info->ExceptionRecord->NumberParameters && i < 4; ++i) {
            wchar_t param[160]{};
            swprintf_s(param, L"FATAL exception parameter[%lu] = 0x%p", i,
                       (void*)info->ExceptionRecord->ExceptionInformation[i]);
            LogEmergencyLine(kLogFatal, param, L"LogUnhandledExceptionFilter");
        }
    }

    LogShutdown();
    return EXCEPTION_EXECUTE_HANDLER;
}

static void LogTerminateHandler()
{
    LogEmergencyLine(kLogFatal, L"FATAL std::terminate called; aborting.",
                     L"LogTerminateHandler");
    LogShutdown();
    std::abort();
}

