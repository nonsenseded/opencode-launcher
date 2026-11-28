// ---------------------------------------------------------------------------
// Process execution
// ---------------------------------------------------------------------------

static bool RunCommand(const std::wstring& commandLine, DWORD* exitCode,
                       std::wstring* output, DWORD timeoutMs = 300000)
{
    if (exitCode) *exitCode = (DWORD)-1;
    if (output) output->clear();
    if (commandLine.empty())
        return false;

    EmitVerbose(L"> Exec (hidden, timeout " +
                (timeoutMs == 0 ? std::wstring(L"none")
                                : std::to_wstring(timeoutMs) + L" ms") +
                L"): " + commandLine);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        EmitVerbose(L"! Exec failed: could not create the stdout/stderr pipe for: " +
                    commandLine);
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = commandLine;
    BOOL created = CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    DWORD createError = created ? 0 : GetLastError();

    CloseHandle(writePipe);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!created) {
        EmitVerbose(L"! Exec failed (CreateProcess error " +
                    std::to_wstring(createError) + L"): " + commandLine);
        CloseHandle(readPipe);
        return false;
    }
    EmitVerbose(L"> Exec PID: " + std::to_wstring(pi.dwProcessId) + L".");

    std::string data;
    ULONGLONG start = GetTickCount64();
    bool timedOut = false;

    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr))
            break;

        if (available > 0) {
            char buf[8192];
            DWORD got = 0;
            DWORD want = available < sizeof(buf) ? available : (DWORD)sizeof(buf);
            if (!ReadFile(readPipe, buf, want, &got, nullptr) || got == 0)
                break;
            if (data.size() < 512 * 1024)
                data.append(buf, got);
            continue;
        }

        DWORD wait = WaitForSingleObject(pi.hProcess, 40);
        if (wait == WAIT_OBJECT_0) {
            for (;;) {
                DWORD left = 0;
                if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &left, nullptr) || left == 0)
                    break;
                char buf[8192];
                DWORD got = 0;
                DWORD want = left < sizeof(buf) ? left : (DWORD)sizeof(buf);
                if (!ReadFile(readPipe, buf, want, &got, nullptr) || got == 0)
                    break;
                if (data.size() < 512 * 1024)
                    data.append(buf, got);
            }
            break;
        }

        if (timeoutMs != 0 && (GetTickCount64() - start) > timeoutMs) {
            EmitVerbose(L"! Exec timed out after " + std::to_wstring(timeoutMs) +
                        L" ms; terminating PID " + std::to_wstring(pi.dwProcessId) +
                        L": " + commandLine);
            TerminateProcess(pi.hProcess, (UINT)-1);
            WaitForSingleObject(pi.hProcess, 2000);
            timedOut = true;
            break;
        }
    }

    DWORD code = (DWORD)-1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (timedOut && code == STILL_ACTIVE)
        code = (DWORD)-1;

    CloseHandle(readPipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    EmitVerbose(L"> Exec exit: " + std::to_wstring(code) + L"; elapsed " +
                std::to_wstring(GetTickCount64() - start) + L" ms; output " +
                std::to_wstring(data.size()) + L" bytes" +
                (timedOut ? L" (timed out)" : L"") + L".");

    if (exitCode) *exitCode = code;
    if (output) *output = BytesToWide(data);
    return true;
}

static void EmitCommandOutput(const std::wstring& text)
{
    size_t start = 0;
    int shown = 0;
    bool truncated = false;

    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        std::wstring line = TrimLine(text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (!line.empty()) {
            if (line.size() > 400)
                line = line.substr(0, 400) + L"...";
            if (shown < 60) {
                EmitLog(L"  " + line);
                ++shown;
            }
            else {
                truncated = true;
                break;
            }
        }
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }

    if (truncated)
        EmitLog(L"  ... output truncated");
}

