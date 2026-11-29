// ---------------------------------------------------------------------------
// OpenCode Desktop process
// ---------------------------------------------------------------------------

static BOOL CALLBACK CloseAppWindowProc(HWND hwnd, LPARAM param)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != (DWORD)param || !IsWindowVisible(hwnd))
        return TRUE;

    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    if (_wcsicmp(cls, L"ConsoleWindowClass") == 0)
        return TRUE;

    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

static void RestoreDesktopCliVersion(const std::wstring& exe);
static void StopPacServer();
static std::wstring DetectOpenCodeCli();
static std::wstring SharedServiceStateFile();
static std::wstring ExtractJsonStringValue(const std::wstring& text,
                                           const wchar_t* key);
static long ExtractJsonIntValue(const std::wstring& text, const wchar_t* key);
static bool IsProcessAlive(DWORD pid);
static bool QueryProcessImagePath(DWORD pid, std::wstring& path);

struct BackgroundServiceState
{
    bool fileFound = false;
    std::wstring file;
    std::wstring id;
    std::wstring version;
    std::wstring url;
    DWORD pid = 0;
    bool alive = false;
    bool isOpenCode = false;
    std::wstring image;
};

static BackgroundServiceState ReadBackgroundServiceState();
static DWORD ReadBackgroundServicePid();
static void LogBackgroundServiceState(const wchar_t* phase);
static ProcessCleanupResult StopOpenCodeBackgroundService();

static void LogCleanupSummary(const ProcessCleanupResult& cleanup)
{
    if (cleanup.survived > 0) {
        EmitLog(L"x Cleanup summary: " + std::to_wstring(cleanup.terminated) +
                L" process(es) terminated, " +
                std::to_wstring(cleanup.survived) +
                L" still running. See the survivor lines above.");
    }
    else {
        EmitLog(L"+ Cleanup summary: " + std::to_wstring(cleanup.terminated) +
                L" process(es) terminated, 0 still running.");
    }
}

static ProcessCleanupResult StopDesktopApp(bool graceful)
{
    ProcessCleanupResult cleanup;
    if (!g_appProcess && !g_appRunning.load())
        return cleanup;

    const bool cli = g_cliMode.load();
    const wchar_t* appName = cli ? L"OpenCode CLI" : L"OpenCode Desktop";
    const DWORD appPid = g_appPid;
    const DWORD servicePid = ReadBackgroundServicePid();

    EmitLog(std::wstring(L"> Stopping ") + appName + L" (" +
            (graceful ? L"graceful" : L"forced") + L", PID " +
            std::to_wstring(appPid) + L")...");
    LogBackgroundServiceState(L"before stop");

    // The CLI owns a console hosted by the default terminal, not a window
    // owned by its own process, so there is nothing to close politely. The
    // job object terminates it (and the console) instead.
    if (!cli && graceful && g_appProcess && appPid) {
        EmitLog(L"> Closing OpenCode Desktop...");
        EnumWindows(CloseAppWindowProc, (LPARAM)appPid);
        if (WaitForSingleObject(g_appProcess, 8000) != WAIT_OBJECT_0)
            EmitLog(L"! OpenCode did not close in time; terminating it.");
    }

    // Kill the whole tree explicitly. The job object covers normal children,
    // but a detached background service can escape it.
    if (appPid) {
        cleanup.Add(KillProcessTree(appPid, true, appName));
    }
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
    }

    if (g_appProcess) {
        const DWORD wait = WaitForSingleObject(g_appProcess, 2000);
        if (wait != WAIT_OBJECT_0) {
            EmitLog(L"! The app process handle did not signal after "
                    L"termination (wait=" + std::to_wstring(wait) + L").");
        }
        CloseHandle(g_appProcess);
        g_appProcess = nullptr;
    }
    if (g_appJob) {
        CloseHandle(g_appJob);
        g_appJob = nullptr;
    }

    std::wstring exePath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        exePath = g_appPath;
        g_appPath.clear();
    }
    g_appPid = 0;
    g_appRunning.store(false);

    StopPacServer();
    if (!cli && !exePath.empty())
        RestoreDesktopCliVersion(exePath);
    EmitLog(std::wstring(L"+ ") + appName +
            L" stopped and its job object closed.");

    cleanup.Add(StopOpenCodeBackgroundService());
    LogCleanupSummary(cleanup);
    return cleanup;
}

// The desktop app and the CLI both record the live background service in
// %USERPROFILE%\.local\state\opencode\service.json. Killing that PID (and its
// tree) is the only reliable way to stop a service that detached itself from
// the app's job object.
static BackgroundServiceState ReadBackgroundServiceState()
{
    BackgroundServiceState state;
    state.file = SharedServiceStateFile();
    if (state.file.empty())
        return state;

    std::wstring text;
    if (!ReadTextFile(state.file, text))
        return state;
    state.fileFound = true;

    state.id = ExtractJsonStringValue(text, L"id");
    state.version = ExtractJsonStringValue(text, L"version");
    state.url = ExtractJsonStringValue(text, L"url");

    const long pid = ExtractJsonIntValue(text, L"pid");
    if (pid <= 0)
        return state;

    state.pid = (DWORD)pid;
    state.alive = IsProcessAlive(state.pid);
    if (!state.alive)
        return state;

    std::wstring image;
    if (!QueryProcessImagePath(state.pid, image))
        return state;
    state.image = image;

    // Guard against a stale service.json whose PID was reused by an unrelated
    // process after the service exited.
    const size_t slash = image.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? image : image.substr(slash + 1);
    for (wchar_t& c : name)
        c = (wchar_t)towlower(c);
    state.isOpenCode = name.find(L"opencode") != std::wstring::npos;
    return state;
}

static DWORD ReadBackgroundServicePid()
{
    const BackgroundServiceState state = ReadBackgroundServiceState();
    if (!state.pid || !state.alive)
        return 0;
    if (!state.isOpenCode) {
        EmitLog(L"! service.json points at a non-OpenCode process (PID " +
                std::to_wstring(state.pid) + L"); ignoring it.");
        return 0;
    }
    return state.pid;
}

static void LogBackgroundServiceState(const wchar_t* phase)
{
    const BackgroundServiceState state = ReadBackgroundServiceState();
    const std::wstring label = (phase && *phase) ? phase : L"state";

    if (!state.fileFound) {
        EmitLog(L"> Background service state (" + label +
                L"): service.json not found at " +
                (state.file.empty() ? std::wstring(L"(unknown)")
                                    : state.file) + L".");
        return;
    }

    std::wstring line = L"> Background service state (" + label + L"): pid=" +
                        (state.pid ? std::to_wstring(state.pid)
                                   : std::wstring(L"(none)")) +
                        L", version=" +
                        (state.version.empty() ? std::wstring(L"(unknown)")
                                               : state.version) +
                        L", url=" +
                        (state.url.empty() ? std::wstring(L"(unknown)")
                                           : state.url);
    if (!state.id.empty())
        line += L", id=" + state.id;

    if (state.pid) {
        if (!state.alive)
            line += L"; process is not running";
        else if (!state.isOpenCode)
            line += L"; process is alive but not an OpenCode image (" +
                    state.image + L"); ignored";
        else
            line += L"; process is running (" + state.image + L")";
    }
    EmitLog(line);

    if (state.pid && state.alive && state.isOpenCode) {
        std::wstring command;
        if (QueryProcessCommandLine(state.pid, command))
            EmitLog(L"> Background service command: " + command);
        else
            EmitLog(L"> Background service command: (unavailable)");
    }
}

static std::wstring OpenCodeServiceCommand(const std::wstring& cli,
                                           const wchar_t* subcommand)
{
    if (EndsWithNoCase(cli, L".cmd") || EndsWithNoCase(cli, L".bat")) {
        std::wstring comspec = GetEnv(L"ComSpec");
        if (comspec.empty())
            comspec = L"cmd.exe";
        return L"\"" + comspec + L"\" /d /s /c \"\"" + cli +
               L"\" service " + subcommand + L"\"";
    }
    return L"\"" + cli + L"\" service " + subcommand;
}

// Runs after the managed app is gone: restart the shared service to flush its
// state, stop it again, then make sure the PID from service.json is really
// dead. Synchronous so closing the launcher cannot exit before cleanup runs.
static ProcessCleanupResult StopOpenCodeBackgroundService()
{
    ProcessCleanupResult cleanup;
    std::wstring cli;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        cli = g_cliPath;
    }
    if (cli.empty())
        cli = DetectOpenCodeCli();

    LogBackgroundServiceState(L"background cleanup start");

    const DWORD knownPid = ReadBackgroundServicePid();
    if (knownPid) {
        EmitLog(L"> Background service PID from service.json: " +
                std::to_wstring(knownPid) +
                L"; terminating its process tree.");
        cleanup.Add(KillProcessTree(knownPid, true,
                                    L"OpenCode background service"));
    }
    else {
        EmitLog(L"> No live OpenCode background service is recorded in "
                L"service.json.");
    }

    if (cli.empty()) {
        EmitLog(L"! OpenCode CLI not found; skipping `opencode service` cleanup.");
        LogBackgroundServiceState(L"background cleanup end");
        if (cleanup.survived == 0) {
            EmitLog(L"+ Background service cleanup verified: no tracked "
                    L"OpenCode service process remains.");
        }
        return cleanup;
    }

    const std::wstring restart = OpenCodeServiceCommand(cli, L"restart");
    const std::wstring stop = OpenCodeServiceCommand(cli, L"stop");

    EmitLog(L"> Running: " + restart);
    DWORD code = (DWORD)-1;
    std::wstring output;
    RunCommand(restart, &code, &output, 8000);
    if (code == 0)
        EmitLog(L"+ opencode service restart completed (exit code 0).");
    else
        EmitLog(L"! opencode service restart returned exit code " +
                std::to_wstring(code) + L".");
    if (!output.empty()) {
        EmitLog(L"> opencode service restart output:");
        EmitCommandOutput(output);
    }

    // Give the fresh service a moment to publish its PID.
    DWORD restartedPid = 0;
    for (int attempt = 0; attempt < 20 && !restartedPid; ++attempt) {
        restartedPid = ReadBackgroundServicePid();
        if (!restartedPid)
            Sleep(100);
    }
    if (restartedPid) {
        EmitLog(L"> Background service restarted with PID " +
                std::to_wstring(restartedPid) + L".");
        std::wstring command;
        if (QueryProcessCommandLine(restartedPid, command))
            EmitLog(L"> Background service command: " + command);
        else
            EmitLog(L"> Background service command: (unavailable)");
    }
    else {
        EmitLog(L"! Background service did not publish a live PID after "
                L"`opencode service restart`.");
    }

    EmitLog(L"> Running: " + stop);
    code = (DWORD)-1;
    output.clear();
    RunCommand(stop, &code, &output, 8000);
    if (code == 0)
        EmitLog(L"+ opencode service stop completed (exit code 0).");
    else
        EmitLog(L"! opencode service stop returned exit code " +
                std::to_wstring(code) + L".");
    if (!output.empty()) {
        EmitLog(L"> opencode service stop output:");
        EmitCommandOutput(output);
    }

    // The service can take a moment to exit after `stop`.
    if (restartedPid) {
        for (int attempt = 0; attempt < 20 && IsProcessAlive(restartedPid); ++attempt)
            Sleep(100);
        if (IsProcessAlive(restartedPid)) {
            EmitLog(L"! Background service PID " +
                    std::to_wstring(restartedPid) +
                    L" survived `opencode service stop`; terminating it.");
            cleanup.Add(KillProcessTree(restartedPid, true,
                                        L"OpenCode background service"));
        }
        else {
            EmitLog(L"+ Background service PID " +
                    std::to_wstring(restartedPid) +
                    L" exited after `opencode service stop`.");
        }
    }

    const DWORD remainingPid = ReadBackgroundServicePid();
    if (remainingPid) {
        EmitLog(L"! service.json still reports a live background service (PID " +
                std::to_wstring(remainingPid) + L"); terminating it.");
        cleanup.Add(KillProcessTree(remainingPid, true,
                                    L"OpenCode background service"));
    }

    LogBackgroundServiceState(L"background cleanup end");
    if (cleanup.survived == 0) {
        EmitLog(L"+ Background service cleanup verified: no tracked OpenCode "
                L"service process remains.");
    }
    else {
        EmitLog(L"x Background service cleanup incomplete: " +
                std::to_wstring(cleanup.survived) +
                L" process(es) survived.");
    }
    return cleanup;
}

static bool QueryProcessImagePath(DWORD pid, std::wstring& path)
{
    path.clear();
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;

    std::vector<wchar_t> buffer(32768, L'\0');
    DWORD size = (DWORD)buffer.size();
    BOOL ok = QueryFullProcessImageNameW(process, 0, buffer.data(), &size);
    CloseHandle(process);

    if (!ok || size == 0)
        return false;
    path.assign(buffer.data(), size);
    return true;
}

// A desktop app that is already running cannot be retro-proxied, because it
// keeps the environment it was started with. Refuse instead of leaking.
//
// The desktop app and the separately installed OpenCode CLI are different
// programs. Both ship an executable named "OpenCode.exe"/"opencode.exe", so the
// image name alone is not enough: only the exact executable being launched
// counts here. The npm CLI must never be treated as the desktop app.
static bool FindRunningDesktopApp(const std::wstring& exe, DWORD* pidOut)
{
    if (exe.empty())
        return false;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;

    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == GetCurrentProcessId())
                continue;
            if (entry.th32ProcessID == g_appPid)
                continue;
            if (_wcsicmp(entry.szExeFile, L"OpenCode.exe") != 0)
                continue;

            std::wstring image;
            if (!QueryProcessImagePath(entry.th32ProcessID, image))
                continue;
            if (_wcsicmp(image.c_str(), exe.c_str()) != 0)
                continue;

            found = true;
            if (pidOut)
                *pidOut = entry.th32ProcessID;
            break;
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return found;
}

struct DesktopWindowSearch
{
    const std::wstring* exe = nullptr;
    DWORD pid = 0;
};

static BOOL CALLBACK DesktopWindowProc(HWND hwnd, LPARAM param)
{
    auto* search = (DesktopWindowSearch*)param;
    if (!IsWindowVisible(hwnd))
        return TRUE;

    RECT bounds{};
    if (!GetWindowRect(hwnd, &bounds) || IsRectEmpty(&bounds))
        return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid)
        return TRUE;

    std::wstring image;
    if (!QueryProcessImagePath(pid, image))
        return TRUE;
    if (_wcsicmp(image.c_str(), search->exe->c_str()) != 0)
        return TRUE;

    search->pid = pid;
    return FALSE;
}

// Only the real app owns a visible top-level window: the --type=renderer and
// --type=utility children share the same image path and would look identical
// to a plain process-name scan.
static bool FindDesktopMainProcess(const std::wstring& exe, DWORD* pidOut)
{
    if (exe.empty())
        return false;

    DesktopWindowSearch search;
    search.exe = &exe;
    EnumWindows(DesktopWindowProc, (LPARAM)&search);
    if (!search.pid)
        return false;
    if (pidOut)
        *pidOut = search.pid;
    return true;
}

