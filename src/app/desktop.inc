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
static void RestartOpenCodeServiceAsync();

static void StopDesktopApp(bool graceful)
{
    if (!g_appProcess && !g_appRunning.load())
        return;

    const bool cli = g_cliMode.load();
    const wchar_t* appName = cli ? L"OpenCode CLI" : L"OpenCode Desktop";

    EmitVerbose(std::wstring(L"> Stopping ") + appName + L" (" +
                (graceful ? L"graceful" : L"forced") + L", PID " +
                std::to_wstring(g_appPid) + L")...");

    // The CLI owns a console hosted by the default terminal, not a window
    // owned by its own process, so there is nothing to close politely. The
    // job object terminates it (and the console) instead.
    if (!cli && graceful && g_appProcess && g_appPid) {
        EmitLog(L"> Closing OpenCode Desktop...");
        EnumWindows(CloseAppWindowProc, (LPARAM)g_appPid);
        if (WaitForSingleObject(g_appProcess, 8000) != WAIT_OBJECT_0)
            EmitLog(L"! OpenCode did not close in time; terminating it.");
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
    RestartOpenCodeServiceAsync();
}

// Hotfix: whenever OpenCode is stopped (Stop button, launcher close, or the app
// exiting by itself) ask the CLI service to restart. That flushes any background
// OpenCode process/state left behind by the managed run. Runs on a detached
// thread so the UI thread is never blocked by the subprocess.
static void RestartOpenCodeServiceAsync()
{
    std::wstring cli;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        cli = g_cliPath;
    }
    if (cli.empty())
        cli = DetectOpenCodeCli();
    if (cli.empty()) {
        EmitVerbose(L"! OpenCode CLI not found; skipping `opencode service restart`.");
        return;
    }

    std::wstring command;
    if (EndsWithNoCase(cli, L".cmd") || EndsWithNoCase(cli, L".bat")) {
        std::wstring comspec = GetEnv(L"ComSpec");
        if (comspec.empty())
            comspec = L"cmd.exe";
        command = L"\"" + comspec + L"\" /d /s /c \"\"" + cli + L"\" service restart\"";
    }
    else {
        command = L"\"" + cli + L"\" service restart";
    }

    EmitVerbose(L"> Clearing background OpenCode state (opencode service restart)...");
    std::thread([command]() {
        DWORD code = (DWORD)-1;
        std::wstring output;
        const bool ok = RunCommand(command, &code, &output, 20000);
        if (ok && code == 0)
            EmitVerbose(L"+ OpenCode service restart completed.");
        else
            EmitVerbose(L"! OpenCode service restart failed (exit code " +
                        std::to_wstring(code) + L").");
    }).detach();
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

