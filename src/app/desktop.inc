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
static long ExtractJsonIntValue(const std::wstring& text, const wchar_t* key);
static bool IsProcessAlive(DWORD pid);
static bool QueryProcessImagePath(DWORD pid, std::wstring& path);
static DWORD ReadBackgroundServicePid();
static void StopOpenCodeBackgroundService();

static void StopDesktopApp(bool graceful)
{
    if (!g_appProcess && !g_appRunning.load())
        return;

    const bool cli = g_cliMode.load();
    const wchar_t* appName = cli ? L"OpenCode CLI" : L"OpenCode Desktop";
    const DWORD appPid = g_appPid;
    const DWORD servicePid = ReadBackgroundServicePid();

    EmitVerbose(std::wstring(L"> Stopping ") + appName + L" (" +
                (graceful ? L"graceful" : L"forced") + L", PID " +
                std::to_wstring(appPid) + L")...");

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
        EmitVerbose(std::wstring(L"> Killing the ") + appName +
                    L" process tree (PID " + std::to_wstring(appPid) + L")...");
        KillProcessTree(appPid, true, appName);
    }
    if (servicePid && servicePid != appPid && IsProcessAlive(servicePid)) {
        EmitVerbose(L"> Killing the OpenCode background service (PID " +
                    std::to_wstring(servicePid) + L")...");
        KillProcessTree(servicePid, true, L"OpenCode background service");
    }

    if (g_appJob)
        TerminateJobObject(g_appJob, 0);

    if (g_appProcess) {
        WaitForSingleObject(g_appProcess, 2000);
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
    EmitVerbose(std::wstring(L"+ ") + appName + L" stopped and its job object closed.");
    StopOpenCodeBackgroundService();
}

// The desktop app and the CLI both record the live background service in
// %USERPROFILE%\.local\state\opencode\service.json. Killing that PID (and its
// tree) is the only reliable way to stop a service that detached itself from
// the app's job object.
static DWORD ReadBackgroundServicePid()
{
    const std::wstring file = SharedServiceStateFile();
    if (file.empty())
        return 0;

    std::wstring text;
    if (!ReadTextFile(file, text))
        return 0;

    const long pid = ExtractJsonIntValue(text, L"pid");
    if (pid <= 0 || !IsProcessAlive((DWORD)pid))
        return 0;

    // Guard against a stale service.json whose PID was reused by an unrelated
    // process after the service exited.
    std::wstring image;
    if (!QueryProcessImagePath((DWORD)pid, image))
        return 0;
    const size_t slash = image.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? image : image.substr(slash + 1);
    for (wchar_t& c : name)
        c = (wchar_t)towlower(c);
    if (name.find(L"opencode") == std::wstring::npos) {
        EmitVerbose(L"! service.json points at a non-OpenCode process (PID " +
                    std::to_wstring(pid) + L"); ignoring it.");
        return 0;
    }
    return (DWORD)pid;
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
static void StopOpenCodeBackgroundService()
{
    std::wstring cli;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        cli = g_cliPath;
    }
    if (cli.empty())
        cli = DetectOpenCodeCli();

    const DWORD knownPid = ReadBackgroundServicePid();
    if (knownPid) {
        EmitVerbose(L"> Killing the OpenCode background service (PID " +
                    std::to_wstring(knownPid) + L")...");
        KillProcessTree(knownPid, true, L"OpenCode background service");
    }

    if (cli.empty()) {
        EmitVerbose(L"! OpenCode CLI not found; skipping `opencode service` cleanup.");
        return;
    }

    const std::wstring restart = OpenCodeServiceCommand(cli, L"restart");
    const std::wstring stop = OpenCodeServiceCommand(cli, L"stop");

    EmitVerbose(L"> Flushing background OpenCode state (opencode service restart)...");
    DWORD code = (DWORD)-1;
    std::wstring output;
    RunCommand(restart, &code, &output, 8000);
    if (code != 0)
        EmitVerbose(L"! OpenCode service restart returned " +
                    std::to_wstring(code) + L".");

    // Give the fresh service a moment to publish its PID.
    DWORD restartedPid = 0;
    for (int attempt = 0; attempt < 20 && !restartedPid; ++attempt) {
        restartedPid = ReadBackgroundServicePid();
        if (!restartedPid)
            Sleep(100);
    }

    EmitVerbose(L"> Stopping the OpenCode background service (opencode service stop)...");
    code = (DWORD)-1;
    output.clear();
    RunCommand(stop, &code, &output, 8000);
    if (code != 0)
        EmitVerbose(L"! OpenCode service stop returned " +
                    std::to_wstring(code) + L".");

    // The service can take a moment to exit after `stop`.
    if (restartedPid) {
        for (int attempt = 0; attempt < 20 && IsProcessAlive(restartedPid); ++attempt)
            Sleep(100);
        if (IsProcessAlive(restartedPid))
            KillProcessTree(restartedPid, true, L"OpenCode background service");
    }

    const DWORD remainingPid = ReadBackgroundServicePid();
    if (remainingPid)
        KillProcessTree(remainingPid, true, L"OpenCode background service");

    EmitVerbose(L"+ OpenCode background service cleanup complete.");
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

