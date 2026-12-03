// ---------------------------------------------------------------------------
// Heartbeat
// ---------------------------------------------------------------------------
//
// Runs on the existing one-second UI timer. Every 15 seconds while a run is
// active it writes a DEBUG snapshot so a stalled tunnel or a vanished child is
// visible in the log without reproducing anything.

static std::wstring ProcessStatText(DWORD pid)
{
    if (!pid)
        return L"n/a";

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
                                 FALSE, pid);
    if (!process)
        return L"gone";

    std::wstring text;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS*)&counters,
                             sizeof(counters)))
        text = L"rss=" + FormatBytes(counters.WorkingSetSize);

    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        ULARGE_INTEGER kernelTicks{};
        ULARGE_INTEGER userTicks{};
        kernelTicks.LowPart = kernel.dwLowDateTime;
        kernelTicks.HighPart = kernel.dwHighDateTime;
        userTicks.LowPart = user.dwLowDateTime;
        userTicks.HighPart = user.dwHighDateTime;
        if (!text.empty())
            text += L", ";
        text += L"cpu=" +
                FormatDuration((kernelTicks.QuadPart + userTicks.QuadPart) / 10000ULL);
    }

    CloseHandle(process);
    return text.empty() ? L"n/a" : text;
}

struct TrackedAppProcess
{
    DWORD pid = 0;
    std::wstring image;
    std::wstring commandLine;
};

static std::vector<TrackedAppProcess> g_trackedAppProcesses;
static DWORD g_trackedAppRoot = 0;
static ULONGLONG g_trackedAppLastTick = 0;

// Logs every child that appears under the managed app, with its full start
// command line, and every child that exits. The tree is sampled every two
// seconds so short-lived helpers are still visible, while unchanged processes
// produce no output.
static void TrackAppProcessTree()
{
    const DWORD root = g_appPid;
    if (!g_appRunning.load() || !root) {
        g_trackedAppProcesses.clear();
        g_trackedAppRoot = 0;
        g_trackedAppLastTick = 0;
        return;
    }

    const ULONGLONG now = GetTickCount64();
    if (g_trackedAppLastTick && now - g_trackedAppLastTick < 2000)
        return;
    g_trackedAppLastTick = now;

    if (root != g_trackedAppRoot) {
        g_trackedAppProcesses.clear();
        g_trackedAppRoot = root;
        EmitLog(L"> Tracking the OpenCode child process tree (root PID " +
                std::to_wstring(root) + L").");
    }

    const std::vector<ProcessTreeEntry> tree = SnapshotProcessTree(root, false);

    for (const auto& entry : tree) {
        bool known = false;
        for (const auto& tracked : g_trackedAppProcesses) {
            if (tracked.pid == entry.pid) {
                known = true;
                break;
            }
        }
        if (!known) {
            EmitLog(L"> Child process started: " + ProcessTreeLine(entry));
        }
    }

    for (const auto& tracked : g_trackedAppProcesses) {
        bool present = false;
        for (const auto& entry : tree) {
            if (entry.pid == tracked.pid) {
                present = true;
                break;
            }
        }
        if (!present) {
            EmitLog(L"+ Child process exited: " + tracked.image + L" (PID " +
                    std::to_wstring(tracked.pid) + L") | " +
                    (tracked.commandLine.empty()
                         ? std::wstring(L"(command line unavailable)")
                         : L"command: " + FlattenSingleLine(tracked.commandLine)) +
                    L".");
        }
    }

    g_trackedAppProcesses.clear();
    for (const auto& entry : tree)
        g_trackedAppProcesses.push_back({entry.pid, entry.image,
                                         entry.commandLine});
}

static void LogHeartbeatTick()
{
    TrackAppProcessTree();

    const bool active = g_appRunning.load() || g_wireProxyRunning.load() ||
                        g_pacListen != INVALID_SOCKET;
    if (!active) {
        g_heartbeatLast = 0;
        g_heartbeatStalled = 0;
        return;
    }

    const ULONGLONG now = GetTickCount64();
    if (!g_heartbeatLast) {
        g_heartbeatLast = now;
        return;
    }
    if (now - g_heartbeatLast < 15000)
        return;

    const ULONGLONG interval = now - g_heartbeatLast;
    g_heartbeatLast = now;

    const long long handshakeAge = g_lastHandshakeTick
                                       ? (long long)(now - g_lastHandshakeTick)
                                       : -1;

    LOG_DEBUG(L"Heartbeat: uptime=" + FormatDuration(now) +
              L", interval=" + FormatDuration(interval) +
              L", wireproxy=" +
              (g_wireProxyRunning.load() ? std::wstring(L"alive") : std::wstring(L"stopped")) +
              L" (pid " + std::to_wstring(g_wireProxyPid) + L", " +
              ProcessStatText(g_wireProxyPid) + L")" +
              L", handshake_age=" +
              (handshakeAge < 0 ? std::wstring(L"never")
                                : FormatDuration((unsigned long long)handshakeAge)) +
              L", tx=" + (g_lastTxBytes < 0 ? std::wstring(L"?")
                                            : std::to_wstring(g_lastTxBytes)) +
              L", rx=" + (g_lastRxBytes < 0 ? std::wstring(L"?")
                                            : std::to_wstring(g_lastRxBytes)) +
              L", pac=" +
              (g_pacListen != INVALID_SOCKET
                   ? std::wstring(L"listening on ") + std::to_wstring(g_pacPort)
                   : std::wstring(L"stopped")) +
              L" (requests=" + std::to_wstring(g_pacRequestCount.load()) + L")" +
              L", app=" +
              (g_appRunning.load()
                   ? std::wstring(L"alive (pid ") + std::to_wstring(g_appPid) +
                         L", " + ProcessStatText(g_appPid) + L")"
                   : std::wstring(L"stopped")) +
              L", app_tree=" + std::to_wstring(g_trackedAppProcesses.size()) +
              L" child(ren)" +
              L", log_lines=" + std::to_wstring(g_logWritten.load()) +
              L", queue=" + std::to_wstring(g_logQueueDepth.load()) + L".");

    if (handshakeAge > 150000) {
        ++g_heartbeatStalled;
        if (g_heartbeatStalled >= 3)
            LOG_WARN(L"Heartbeat: WireGuard handshake is " +
                     FormatDuration((unsigned long long)handshakeAge) +
                     L" old and has not advanced for " +
                     std::to_wstring(g_heartbeatStalled) + L" beats.");
    }
    else {
        g_heartbeatStalled = 0;
    }

    if (g_appRunning.load() && g_appPid && !IsProcessAlive(g_appPid))
        LOG_WARN(L"Heartbeat: app process " + std::to_wstring(g_appPid) +
                 L" is gone without a logged exit.");
}

