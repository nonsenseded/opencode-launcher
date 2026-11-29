// ---------------------------------------------------------------------------
// Shared v2 background service
// ---------------------------------------------------------------------------
//
// OpenCode 2.x keeps one local background service per user and records it in
// %USERPROFILE%\.local\state\opencode\service.json. The desktop app and the
// separate OpenCode CLI both use that file. At startup the desktop compares the
// running service version with the version of its own bundled CLI and, on a
// mismatch, stops the service and spawns its own. Against a running CLI that
// turns into a kill/respawn fight on the same port, which the renderer reports
// as "Can't reach this server".
//
// Aligning the desktop's expected version with the already running service lets
// the desktop adopt it instead. The file is restored again when no service is
// running, so the desktop falls back to its bundled CLI.

static std::wstring ExtractJsonStringValue(const std::wstring& text, const wchar_t* key)
{
    std::wstring needle = L"\"" + std::wstring(key) + L"\"";
    size_t pos = text.find(needle);
    if (pos == std::wstring::npos)
        return L"";
    pos = text.find(L':', pos + needle.size());
    if (pos == std::wstring::npos)
        return L"";
    size_t open = text.find(L'"', pos + 1);
    if (open == std::wstring::npos)
        return L"";
    size_t close = text.find(L'"', open + 1);
    if (close == std::wstring::npos)
        return L"";
    return text.substr(open + 1, close - open - 1);
}

static long ExtractJsonIntValue(const std::wstring& text, const wchar_t* key)
{
    std::wstring needle = L"\"" + std::wstring(key) + L"\"";
    size_t pos = text.find(needle);
    if (pos == std::wstring::npos)
        return 0;
    pos = text.find(L':', pos + needle.size());
    if (pos == std::wstring::npos)
        return 0;
    return wcstol(text.c_str() + pos + 1, nullptr, 10);
}

static bool IsProcessAlive(DWORD pid)
{
    if (pid == 0)
        return false;
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, pid);
    if (!process)
        return false;

    DWORD code = 0;
    bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
                 GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
}

static std::wstring SharedServiceStateFile()
{
    std::wstring stateDir = GetEnv(L"XDG_STATE_HOME");
    if (stateDir.empty()) {
        std::wstring home = GetEnv(L"USERPROFILE");
        if (home.empty())
            return L"";
        stateDir = home + L"\\.local\\state";
    }
    return stateDir + L"\\opencode\\service.json";
}

// Returns the version of a live local background service, or an empty string
// when no service is currently running.
static std::wstring QueryLiveServiceVersion()
{
    std::wstring file = SharedServiceStateFile();
    if (file.empty())
        return L"";

    std::wstring text;
    if (!ReadTextFile(file, text))
        return L"";

    std::wstring version = ExtractJsonStringValue(text, L"version");
    long pid = ExtractJsonIntValue(text, L"pid");
    if (version.empty() || !IsProcessAlive((DWORD)pid))
        return L"";
    return version;
}

static std::wstring DesktopBundledCliVersion(const std::wstring& exe)
{
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
    if (size == 0)
        return L"";

    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data()))
        return L"";

    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", (void**)&info, &length) || !info)
        return L"";

    wchar_t buf[64];
    swprintf_s(buf, L"%u.%u.%u",
               HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
               HIWORD(info->dwFileVersionLS));
    return buf;
}

static std::wstring DesktopCliVersionFile(const std::wstring& exe)
{
    size_t slash = exe.find_last_of(L"\\/");
    std::wstring dir = slash == std::wstring::npos ? L"" : exe.substr(0, slash);
    if (dir.empty())
        return L"";
    return dir + L"\\resources\\opencode-cli.version";
}

static void RestoreDesktopCliVersion(const std::wstring& exe)
{
    std::wstring file = DesktopCliVersionFile(exe);
    std::wstring builtin = DesktopBundledCliVersion(exe);
    if (file.empty() || builtin.empty())
        return;

    std::wstring current;
    ReadTextFile(file, current);
    current = TrimSpaces(current);
    if (_wcsicmp(current.c_str(), builtin.c_str()) == 0)
        return;

    if (WriteTextFile(file, builtin))
        EmitLog(L"> Restored the desktop's own background service version (" +
                builtin + L").");
}

// Must run before the desktop starts: the version is read during startup.
static void SyncDesktopServiceVersion(const std::wstring& exe)
{
    std::wstring file = DesktopCliVersionFile(exe);
    std::wstring builtin = DesktopBundledCliVersion(exe);
    if (file.empty() || builtin.empty()) {
        EmitVerbose(L"! Desktop background service version file is unavailable; "
                    L"leaving it untouched.");
        return;
    }

    std::wstring live = QueryLiveServiceVersion();
    std::wstring target = live.empty() ? builtin : live;
    EmitVerbose(L"> Desktop CLI version: bundled " + builtin +
                (live.empty() ? L"; no live service." : L"; live service " + live + L"."));

    std::wstring current;
    ReadTextFile(file, current);
    current = TrimSpaces(current);
    if (_wcsicmp(current.c_str(), target.c_str()) == 0) {
        EmitVerbose(L"+ Desktop background service version already matches " +
                    target + L".");
        return;
    }

    if (!WriteTextFile(file, target)) {
        EmitLog(L"! Could not update the desktop background service version.");
        return;
    }

    if (_wcsicmp(target.c_str(), builtin.c_str()) != 0)
        EmitLog(L"+ Sharing the running OpenCode CLI service (version " +
                target + L").");
    else
        EmitLog(L"> Desktop background service version set to " + target + L".");
}

// The desktop app forces "--proxy-bypass-list=<-loopback>" at startup, which
// overrides any bypass list passed on the command line and sends its own
// renderer-to-local-service traffic through the proxy. The proxy tunnel cannot
// reach loopback, which the app reports as "Can't reach this server".
//
// A PAC script avoids that: Chromium asks the PAC per URL and honours DIRECT
// for loopback, while the command-line bypass rules are irrelevant. The script
// is served from a tiny local HTTP server for the lifetime of the desktop app.
static SOCKET g_pacListen = INVALID_SOCKET;
static std::thread g_pacThread;
static std::atomic<bool> g_pacStop{false};
static std::wstring g_pacBody;
static int g_pacPort = 0;

static void StopPacServer();

static void PacServerLoop()
{
    while (!g_pacStop.load()) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(g_pacListen, &set);
        timeval timeout{};
        timeout.tv_usec = 200000;
        int ready = select(0, &set, nullptr, nullptr, &timeout);
        if (ready <= 0)
            continue;

        SOCKET client = accept(g_pacListen, nullptr, nullptr);
        if (client == INVALID_SOCKET)
            continue;

        char request[2048]{};
        int got = recv(client, request, sizeof(request) - 1, 0);
        if (got > 0) {
            g_pacRequestCount.fetch_add(1);
            std::string requestText(request, got);
            size_t lineEnd = requestText.find("\r\n");
            std::string requestLine = requestText.substr(
                0, lineEnd == std::string::npos ? requestText.size() : lineEnd);
            EmitVerbose(L"> PAC request: " + BytesToWide(requestLine));
            LOG_DEBUG(L"PAC request body: " + std::to_wstring(got) + L" bytes.");

            std::string body = WideToUtf8(g_pacBody);
            std::string response =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: application/x-ns-proxy-autoconfig\r\n"
                "Cache-Control: no-store\r\n"
                "Connection: close\r\n"
                "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            send(client, response.data(), (int)response.size(), 0);
            EmitVerbose(L"+ PAC response: 200 OK, " +
                        std::to_wstring(response.size()) + L" bytes.");
        }
        shutdown(client, SD_BOTH);
        closesocket(client);
    }
}

static bool StartPacServer(const std::wstring& upstream)
{
    StopPacServer();

    g_pacBody =
        L"function FindProxyForURL(url, host) {\n"
        L"  if (host == \"127.0.0.1\" || host == \"localhost\" || host == \"::1\" ||\n"
        L"      host == \"[::1]\" || host == \"0.0.0.0\" || isPlainHostName(host) ||\n"
        L"      shExpMatch(host, \"127.*\") || shExpMatch(host, \"*.local\"))\n"
        L"    return \"DIRECT\";\n"
        L"  return \"PROXY " + upstream + L"\";\n"
        L"}\n";

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
        return false;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(listener, (sockaddr*)&address, sizeof(address)) != 0 ||
        listen(listener, 8) != 0) {
        closesocket(listener);
        return false;
    }

    sockaddr_in bound{};
    int length = sizeof(bound);
    if (getsockname(listener, (sockaddr*)&bound, &length) != 0) {
        closesocket(listener);
        return false;
    }

    g_pacPort = ntohs(bound.sin_port);
    g_pacListen = listener;
    g_pacStop.store(false);
    g_pacThread = std::thread(PacServerLoop);
    EmitVerbose(L"+ PAC server listening on 127.0.0.1:" +
                std::to_wstring(g_pacPort) + L" (upstream http://" + upstream + L").");
    LOG_DEBUG(L"PAC body: " + std::to_wstring(g_pacBody.size()) +
              L" characters; upstream=" + upstream + L".");
    LogMultiline(kLogTrace, L"StartPacServer", g_pacBody);
    return true;
}

static void StopPacServer()
{
    const bool wasRunning = g_pacListen != INVALID_SOCKET || g_pacThread.joinable();
    if (wasRunning)
        EmitVerbose(L"> Stopping the PAC server (port " + std::to_wstring(g_pacPort) +
                    L")...");
    g_pacStop.store(true);
    if (g_pacListen != INVALID_SOCKET) {
        closesocket(g_pacListen);
        g_pacListen = INVALID_SOCKET;
    }
    if (g_pacThread.joinable())
        g_pacThread.join();
    g_pacPort = 0;
    if (wasRunning)
        EmitVerbose(L"+ PAC server stopped.");
}

static bool LaunchDesktopApp(const std::wstring& exe)
{
    // The desktop reads its expected background service version while it
    // starts, so align it with any already running CLI service first.
    SyncDesktopServiceVersion(exe);

    std::wstring proxy;
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        proxy = g_routeProxy;
    }
    EmitVerbose(proxy.empty()
                    ? L"! No local proxy is active; launching the desktop without proxy switches."
                    : L"> Desktop proxy: http://" + proxy);

    std::wstring command = L"\"" + exe + L"\"";

    // Chromium switches cover the renderer, the updater and all web content.
    // The environment block covers the Node main process and the bundled
    // opencode-cli service it spawns. Loopback stays direct so the renderer
    // can still talk to its local service.
    if (!proxy.empty()) {
        if (StartPacServer(proxy)) {
            command += L" --proxy-pac-url=\"http://127.0.0.1:" +
                       std::to_wstring(g_pacPort) + L"/proxy.pac\"";
            EmitVerbose(L"+ Desktop will use the PAC URL http://127.0.0.1:" +
                        std::to_wstring(g_pacPort) + L"/proxy.pac");
        }
        else {
            EmitLog(L"! Could not start the local bypass proxy; using the plain proxy switch.");
            command += L" --proxy-server=\"http://" + proxy + L"\"";
        }
    }

    std::vector<wchar_t> envBlock;
    if (!BuildEnvBlock(GetEnv(L"APPDATA"), envBlock)) {
        EmitLog(L"x Could not build the child process environment.");
        return false;
    }

    g_appJob = CreateJobObjectW(nullptr, nullptr);
    if (g_appJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_appJob, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
        EmitVerbose(L"+ Desktop job object created (kill on launcher close).");
    }
    else {
        EmitVerbose(L"! Could not create a job object for the desktop app.");
    }

    std::wstring workDir = exe;
    size_t slash = workDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        workDir.resize(slash);
    else
        workDir.clear();

    EmitLog(L"> Command: " + command);
    EmitLog(L"> Working directory: " + (workDir.empty() ? std::wstring(L"(default)") : workDir));
    EmitVerbose(L"> Desktop creation flags: CREATE_UNICODE_ENVIRONMENT; inherited handles: no; environment block: " +
                std::to_wstring(envBlock.size()) + L" UTF-16 code units.");

    STARTUPINFOW si{};
    si.cb = sizeof(si);

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,                             CREATE_UNICODE_ENVIRONMENT,
                             envBlock.data(), workDir.empty() ? nullptr : workDir.c_str(),
                             &si, &pi);
    if (!ok) {
        DWORD error = GetLastError();
        EmitLog(L"x Could not launch OpenCode Desktop (error " +
                std::to_wstring(error) + L").");
        if (g_appJob) {
            CloseHandle(g_appJob);
            g_appJob = nullptr;
        }
        StopPacServer();
        return false;
    }

    BOOL assignedToJob = g_appJob ? AssignProcessToJobObject(g_appJob, pi.hProcess) : FALSE;

    CloseHandle(pi.hThread);

    g_appProcess = pi.hProcess;
    g_appPid = pi.dwProcessId;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        g_appPath = exe;
    }
    g_appRunning.store(true);

    EmitLog(L"+ OpenCode Desktop launched.");
    EmitVerbose(L"> Desktop PID: " + std::to_wstring(pi.dwProcessId) +
                L"; job assignment: " + (assignedToJob ? L"yes" : L"no") + L".");
    if (!proxy.empty())
        EmitLog(L"  Proxy: http://" + proxy);

    // The desktop caches the version during startup. Put the install back to
    // its own bundled version afterwards so a later launch outside this
    // launcher still works.
    std::thread([exe]() {
        Sleep(15000);
        EmitVerbose(L"> Restoring the desktop's bundled background service version...");
        RestoreDesktopCliVersion(exe);
    }).detach();

    return true;
}

// Starts the terminal CLI in a new console. With Windows Terminal set as the
// default terminal, Windows hosts that console in a new terminal tab/window.
// The CLI gets the proxy through its environment only; Chromium switches are a
// desktop-app concept.
static bool LaunchCliApp(const std::wstring& exe)
{
    std::wstring proxy;
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        proxy = g_routeProxy;
    }
    EmitVerbose(proxy.empty()
                    ? L"! No local proxy is active; launching the CLI without proxy variables."
                    : L"> CLI proxy: http://" + proxy);

    std::wstring command;
    if (EndsWithNoCase(exe, L".cmd") || EndsWithNoCase(exe, L".bat")) {
        // npm installs the CLI as a cmd shim. Running it directly would make
        // CreateProcess reject the file, so go through cmd.exe.
        std::wstring comspec = GetEnv(L"ComSpec");
        if (comspec.empty())
            comspec = L"cmd.exe";
        command = L"\"" + comspec + L"\" /d /s /c \"\"" + exe + L"\"\"";
    }
    else {
        command = L"\"" + exe + L"\"";
    }

    std::vector<wchar_t> envBlock;
    if (!BuildEnvBlock(GetEnv(L"APPDATA"), envBlock, ParentDirectory(exe))) {
        EmitLog(L"x Could not build the child process environment.");
        return false;
    }

    g_appJob = CreateJobObjectW(nullptr, nullptr);
    if (g_appJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_appJob, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
        EmitVerbose(L"+ CLI job object created (kill on launcher close).");
    }
    else {
        EmitVerbose(L"! Could not create a job object for the CLI.");
    }

    std::wstring workDir = GetEnv(L"USERPROFILE");
    if (workDir.empty())
        workDir = GetEnv(L"HOMEDRIVE") + GetEnv(L"HOMEPATH");

    EmitLog(L"> Command: " + command);
    EmitLog(L"> Working directory: " + (workDir.empty() ? std::wstring(L"(default)") : workDir));
    EmitVerbose(L"> CLI creation flags: CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT; "
                L"inherited handles: no; environment block: " +
                std::to_wstring(envBlock.size()) + L" UTF-16 code units.");

    STARTUPINFOW si{};
    si.cb = sizeof(si);

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                             CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT,
                             envBlock.data(), workDir.empty() ? nullptr : workDir.c_str(),
                             &si, &pi);
    if (!ok) {
        DWORD error = GetLastError();
        EmitLog(L"x Could not launch OpenCode CLI (error " +
                std::to_wstring(error) + L").");
        if (g_appJob) {
            CloseHandle(g_appJob);
            g_appJob = nullptr;
        }
        return false;
    }

    BOOL assignedToJob = g_appJob ? AssignProcessToJobObject(g_appJob, pi.hProcess) : FALSE;

    CloseHandle(pi.hThread);

    g_appProcess = pi.hProcess;
    g_appPid = pi.dwProcessId;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        g_appPath = exe;
    }
    g_appRunning.store(true);

    EmitLog(L"+ OpenCode CLI launched in a new terminal window.");
    EmitVerbose(L"> CLI PID: " + std::to_wstring(pi.dwProcessId) +
                L"; terminal: system default (new console); job assignment: " +
                (assignedToJob ? L"yes" : L"no") + L".");
    if (!proxy.empty())
        EmitLog(L"  Proxy: http://" + proxy);

    return true;
}

// Polled from the UI timer: notice the desktop app exiting so the toolbar and
// the panel can be updated.
static void AdoptRestartedDesktop(DWORD pid)
{
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, pid);
    if (!process)
        return;   // the next tick retries

    if (g_appProcess)
        CloseHandle(g_appProcess);
    g_appProcess = process;
    g_appPid = pid;
    g_appRestartDeadline = 0;

    EmitVerbose(L"> Desktop restarted itself (PID " + std::to_wstring(pid) +
                L"); keeping the tunnel and the PAC server up.");
    EmitLog(L"+ OpenCode Desktop restarted (update); the proxy stays up.");
    EmitStatus(L"Running.");
    if (g_main)
        UpdateUiState(g_main);
}

static void CheckDesktopAppState()
{
    if (!g_appRunning.load() || !g_appProcess)
        return;

    const bool ended = WaitForSingleObject(g_appProcess, 0) == WAIT_OBJECT_0;

    std::wstring appPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        appPath = g_appPath;
    }

    if (!ended) {
        if (g_appRestartDeadline) {
            g_appRestartDeadline = 0;
            EmitVerbose(L"> Desktop process is running again.");
        }
        return;
    }

    if (ended && g_cliMode.load()) {
        // The CLI has no embedded browser and never restarts itself; once the
        // terminal command exits, the run is over.
        const DWORD appPid = g_appPid;
        const DWORD servicePid = ReadBackgroundServicePid();
        DWORD code = 0;
        GetExitCodeProcess(g_appProcess, &code);
        CloseHandle(g_appProcess);
        g_appProcess = nullptr;

        ProcessCleanupResult cleanup;
        LogBackgroundServiceState(L"before stop");
        if (appPid)
            cleanup.Add(KillProcessTree(appPid, true, L"OpenCode CLI"));
        if (servicePid && servicePid != appPid && IsProcessAlive(servicePid)) {
            EmitLog(L"> The background service PID is outside the app tree; "
                    L"terminating it separately.");
            cleanup.Add(KillProcessTree(servicePid, true,
                                        L"OpenCode background service"));
        }
        if (g_appJob) {
            if (TerminateJobObject(g_appJob, 0)) {
                EmitLog(L"+ Terminated the app job object; any remaining job "
                        L"processes were killed.");
            }
            else {
                EmitLog(L"! TerminateJobObject failed (error " +
                        std::to_wstring(GetLastError()) + L").");
            }
            CloseHandle(g_appJob);
            g_appJob = nullptr;
        }
        g_appPid = 0;
        {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            g_appPath.clear();
        }
        g_appRunning.store(false);
        StopPacServer();
        cleanup.Add(StopOpenCodeBackgroundService());
        LogCleanupSummary(cleanup);

        std::wstring line = L"[OpenCode CLI exited";
        if (code)
            line += L" with code " + std::to_wstring(code);
        line += L"]  Press Start to launch it again.";
        EmitVerbose(L"> CLI process exited with code " +
                    std::to_wstring(code) + L".");
        EmitLog(L"");
        EmitLog(line);
        EmitStatus(L"OpenCode CLI exited. Press Start to launch it again.");

        if (g_main)
            UpdateUiState(g_main);
        return;
    }

    // The desktop quits with code 0 to install an update and immediately starts
    // a new process. Keep the tunnel and the PAC server alive across that
    // window, otherwise the relaunched app comes up pointing at a dead proxy.
    DWORD restartedPid = 0;
    if (FindDesktopMainProcess(appPath, &restartedPid) &&
        restartedPid != g_appPid) {
        AdoptRestartedDesktop(restartedPid);
        return;
    }

    if (!g_appRestartDeadline) {
        g_appRestartDeadline = GetTickCount64() + 15000;
        EmitVerbose(L"> Desktop process ended; waiting for it to restart...");
        return;
    }
    if (GetTickCount64() < g_appRestartDeadline)
        return;
    g_appRestartDeadline = 0;

    const DWORD appPid = g_appPid;
    const DWORD servicePid = ReadBackgroundServicePid();
    DWORD code = 0;
    GetExitCodeProcess(g_appProcess, &code);
    CloseHandle(g_appProcess);
    g_appProcess = nullptr;

    ProcessCleanupResult cleanup;
    LogBackgroundServiceState(L"before stop");
    if (appPid)
        cleanup.Add(KillProcessTree(appPid, true, L"OpenCode Desktop"));
    if (servicePid && servicePid != appPid && IsProcessAlive(servicePid)) {
        EmitLog(L"> The background service PID is outside the app tree; "
                L"terminating it separately.");
        cleanup.Add(KillProcessTree(servicePid, true,
                                    L"OpenCode background service"));
    }
    if (g_appJob) {
        if (TerminateJobObject(g_appJob, 0)) {
            EmitLog(L"+ Terminated the app job object; any remaining job "
                    L"processes were killed.");
        }
        else {
            EmitLog(L"! TerminateJobObject failed (error " +
                    std::to_wstring(GetLastError()) + L").");
        }
        CloseHandle(g_appJob);
        g_appJob = nullptr;
    }
    g_appPid = 0;
    std::wstring exitedPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        exitedPath = g_appPath;
        g_appPath.clear();
    }
    g_appRunning.store(false);

    StopPacServer();
    cleanup.Add(StopOpenCodeBackgroundService());
    LogCleanupSummary(cleanup);
    if (!exitedPath.empty())
        RestoreDesktopCliVersion(exitedPath);

    std::wstring line = L"[OpenCode Desktop exited";
    if (code)
        line += L" with code " + std::to_wstring(code);
    line += L"]  Press Start to launch it again.";
    EmitVerbose(L"> Desktop process exited with code " +
                std::to_wstring(code) + L".");
    EmitLog(L"");
    EmitLog(line);
    EmitStatus(L"OpenCode exited. Press Start to launch it again.");

    if (g_main)
        UpdateUiState(g_main);
}

