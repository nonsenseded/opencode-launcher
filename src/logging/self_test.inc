// ---------------------------------------------------------------------------
// Built-in logging self-test (--self-test)
// ---------------------------------------------------------------------------
//
// Offline checks for the pieces that are easy to break: redaction, level
// parsing and marker mapping, log rotation and the unwritable-file fallback.
// It runs before any window or network work and exits with 0 (pass) or 1.

static int RunLoggingSelfTest()
{
    int failures = 0;
    std::wstring output;

    auto check = [&](const wchar_t* name, bool ok) {
        output += std::wstring(ok ? L"PASS  " : L"FAIL  ") + name + L"\r\n";
        if (!ok)
            ++failures;
    };

    // 1. Redaction (existing behaviour must be preserved).
    check(L"redact PrivateKey",
          RedactSecrets(L"PrivateKey = abc123") == L"PrivateKey = ***");
    check(L"redact URL credentials",
          RedactSecrets(L"http://user:pass@host/x") == L"http://***@host/x");
    check(L"redact token",
          RedactSecrets(L"token: s3cr3t") == L"token: ***");
    check(L"keep public key",
          RedactSecrets(L"PublicKey = hQONnUgvBENZlhPbhTJGi") ==
              L"PublicKey = hQONnUgvBENZlhPbhTJGi");

    // 2. Level resolution.
    int level = -1;
    check(L"parse trace", ParseLogLevelText(L"trace", &level) && level == kLogTrace);
    check(L"parse DEBUG", ParseLogLevelText(L"DEBUG", &level) && level == kLogDebug);
    check(L"parse warn", ParseLogLevelText(L"warn", &level) && level == kLogWarn);
    check(L"parse error", ParseLogLevelText(L"error", &level) && level == kLogError);
    check(L"parse off", ParseLogLevelText(L"off", &level) && level == kLogOff);
    check(L"reject unknown level", !ParseLogLevelText(L"chatty", &level));

    // 3. Marker mapping and legacy parsing.
    check(L"marker + is INFO", LevelForMarker(L'+') == kLogInfo);
    check(L"marker > is INFO", LevelForMarker(L'>') == kLogInfo);
    check(L"marker ! is WARN", LevelForMarker(L'!') == kLogWarn);
    check(L"marker x is ERROR", LevelForMarker(L'x') == kLogError);
    check(L"marker | is DEBUG", LevelForMarker(L'|') == kLogDebug);
    check(L"DEBUG marker is ~", MarkerForLevel(kLogDebug) == L'~');
    check(L"legacy config marker parsed",
          ParseLogLine(L"  | [Interface]").marker == L'|' &&
              ParseLogLine(L"  | [Interface]").body == L"[Interface]");
    check(L"plain line has no marker", ParseLogLine(L"OpenCode Launcher").marker == L'-');

    // 4. Timestamp shape.
    const std::wstring stamp = IsoTimestamp();
    check(L"ISO 8601 timestamp shape",
          stamp.size() >= 29 && stamp[4] == L'-' && stamp[10] == L'T' &&
              (stamp.find(L'+') != std::wstring::npos ||
               stamp.find(L'-', 11) != std::wstring::npos));

    // 5. Rotation, using a scratch directory.
    wchar_t tempRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempRoot);
    std::wstring dir = std::wstring(tempRoot) + L"opencode-launcher-selftest-" +
                       std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    SetEnvironmentVariableW(L"LAUNCHER_LOG_DIR", dir.c_str());

    g_logFileReady = false;
    g_logArchivedPath.clear();
    g_logRotateBytes = 64;
    g_logFallbackLogged = false;

    check(L"log file opens", OpenLogFileLocked() &&
                                 g_logFile != INVALID_HANDLE_VALUE);

    LogRecord record;
    record.level = kLogInfo;
    record.fileLine = L"self-test rotation payload that is longer than sixty-four bytes";
    WriteLogRecord(record);
    WriteLogRecord(record);

    {
        WIN32_FIND_DATAW data{};
        std::wstring pattern = dir + L"\\launcher-*.log";
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        bool found = find != INVALID_HANDLE_VALUE;
        if (found)
            FindClose(find);
        check(L"rotation creates launcher-*.log archive", found);
    }

    // Pruning keeps only the five newest rotation archives.
    for (int i = 0; i < 7; ++i) {
        wchar_t name[64]{};
        swprintf_s(name, L"\\launcher-%04d.log", i);
        std::wstring path = dir + name;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }
    PruneRotatedLogs(dir);
    {
        int count = 0;
        WIN32_FIND_DATAW data{};
        std::wstring pattern = dir + L"\\launcher-*.log";
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    ++count;
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        check(L"rotation keeps at most five archives", count <= kLogKeepArchives);
    }

    // 6. Unwritable log file falls back instead of throwing.
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    std::wstring blocker = dir + L"\\blocker";
    HANDLE blockerFile = CreateFileW(blocker.c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (blockerFile != INVALID_HANDLE_VALUE)
        CloseHandle(blockerFile);

    g_logFileReady = true;      // skip the archive step on the retry
    g_logFallbackLogged = false;
    SetEnvironmentVariableW(L"LAUNCHER_LOG_DIR", (blocker + L"\\log").c_str());
    TryOpenLogFile();
    check(L"unwritable log falls back to the panel",
          g_logFallbackLogged && g_logFile == INVALID_HANDLE_VALUE);

    // Clean up.
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    SetEnvironmentVariableW(L"LAUNCHER_LOG_DIR", nullptr);
    SetEnvironmentVariableW(L"LAUNCHER_LOG_ROTATE_BYTES", nullptr);
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);

    output += L"\r\n";
    output += failures == 0 ? L"RESULT: all logging self-tests passed\r\n"
                            : L"RESULT: " + std::to_wstring(failures) +
                                  L" logging self-test(s) failed\r\n";

    std::string utf8 = WideToUtf8(output);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(out, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    }
    return failures == 0 ? 0 : 1;
}

