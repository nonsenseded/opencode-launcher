// ---------------------------------------------------------------------------
// Process execution
// ---------------------------------------------------------------------------

static bool IsProcessAlive(DWORD pid);
static bool QueryProcessImagePath(DWORD pid, std::wstring& path);

struct ProcessCleanupResult
{
    int initial = 0;
    int terminated = 0;
    int survived = 0;
    std::vector<std::wstring> survivors;

    void Add(const ProcessCleanupResult& other)
    {
        initial += other.initial;
        terminated += other.terminated;
        survived += other.survived;
        survivors.insert(survivors.end(), other.survivors.begin(),
                         other.survivors.end());
    }
};

static ProcessCleanupResult KillProcessTree(DWORD rootPid, bool includeRoot,
                                            const wchar_t* reason);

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
                        L" and its children: " + commandLine);
            KillProcessTree(pi.dwProcessId, true, L"command");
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

// ---------------------------------------------------------------------------
// Process tree inspection and termination
// ---------------------------------------------------------------------------
//
// The launcher logs the whole tree it is about to stop, including each child's
// start command line, and verifies every termination. This matters because a
// detached background service can escape the job object: the log must show
// what was found and whether it is really gone.

struct ProcessSnapshotEntry
{
    DWORD pid = 0;
    DWORD parentPid = 0;
    std::wstring image;
};

struct ProcessTreeEntry
{
    DWORD pid = 0;
    DWORD parentPid = 0;
    std::wstring image;
    std::wstring path;
    std::wstring commandLine;
    int depth = 0;
};

typedef LONG (NTAPI *NtQueryInformationProcessFn)(HANDLE, ULONG, PVOID, ULONG,
                                                  PULONG);

struct ProcessCommandLineInfo
{
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

static std::vector<ProcessSnapshotEntry> SnapshotProcesses()
{
    std::vector<ProcessSnapshotEntry> entries;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return entries;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            ProcessSnapshotEntry item;
            item.pid = entry.th32ProcessID;
            item.parentPid = entry.th32ParentProcessID;
            item.image = entry.szExeFile;
            entries.push_back(std::move(item));
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return entries;
}

// NtQueryInformationProcess(ProcessCommandLineInformation) is the only way to
// read another process's command line without WMI. It needs only
// PROCESS_QUERY_LIMITED_INFORMATION, so it works for normal same-user children.
static bool QueryProcessCommandLine(DWORD pid, std::wstring& commandLine)
{
    commandLine.clear();
    if (!pid)
        return false;

    static NtQueryInformationProcessFn query = []() -> NtQueryInformationProcessFn {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll)
            return nullptr;
        return (NtQueryInformationProcessFn)GetProcAddress(
            ntdll, "NtQueryInformationProcess");
    }();
    if (!query)
        return false;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;

    // 60 = ProcessCommandLineInformation (Windows 8.1 and later).
    ULONG size = 0;
    query(process, 60, nullptr, 0, &size);
    if (size == 0) {
        CloseHandle(process);
        return false;
    }

    std::vector<BYTE> buffer(size + sizeof(wchar_t) * 2);
    ULONG returned = 0;
    const LONG status = query(process, 60, buffer.data(),
                              (ULONG)buffer.size(), &returned);
    CloseHandle(process);
    if (status < 0)
        return false;

    auto* info = reinterpret_cast<ProcessCommandLineInfo*>(buffer.data());
    if (!info->Buffer || info->Length == 0)
        return false;

    commandLine.assign(info->Buffer, info->Length / sizeof(wchar_t));
    return true;
}

// Builds the live descendant list in breadth-first order, so the log can indent
// children under their parent. The root is included only when it still exists.
static std::vector<ProcessTreeEntry> SnapshotProcessTree(DWORD rootPid,
                                                         bool includeRoot)
{
    std::vector<ProcessTreeEntry> tree;
    if (!rootPid)
        return tree;

    const std::vector<ProcessSnapshotEntry> snapshot = SnapshotProcesses();

    struct PendingProcess
    {
        DWORD pid = 0;
        int depth = 0;
    };

    bool rootExists = false;
    for (const auto& entry : snapshot) {
        if (entry.pid == rootPid) {
            rootExists = true;
            break;
        }
    }

    std::vector<PendingProcess> pending;
    if (includeRoot && rootExists) {
        pending.push_back({rootPid, 0});
    }
    else {
        for (const auto& entry : snapshot) {
            if (entry.parentPid == rootPid)
                pending.push_back({entry.pid, 1});
        }
    }

    for (size_t i = 0; i < pending.size(); ++i) {
        const DWORD pid = pending[i].pid;
        if (!pid || pid == GetCurrentProcessId())
            continue;

        bool seen = false;
        for (const auto& item : tree) {
            if (item.pid == pid) {
                seen = true;
                break;
            }
        }
        if (seen)
            continue;

        ProcessTreeEntry item;
        item.pid = pid;
        item.depth = pending[i].depth;
        for (const auto& entry : snapshot) {
            if (entry.pid == pid) {
                item.parentPid = entry.parentPid;
                item.image = entry.image;
                break;
            }
        }

        std::wstring path;
        if (QueryProcessImagePath(pid, path) && !path.empty())
            item.path = path;
        else
            item.path = item.image;

        QueryProcessCommandLine(pid, item.commandLine);
        tree.push_back(std::move(item));

        for (const auto& entry : snapshot) {
            if (entry.parentPid == pid)
                pending.push_back({entry.pid, pending[i].depth + 1});
        }
    }

    return tree;
}

static std::wstring ProcessDisplayName(const ProcessTreeEntry& entry)
{
    std::wstring text = entry.image.empty() ? L"process" : entry.image;
    text += L" (PID " + std::to_wstring(entry.pid);
    if (entry.parentPid)
        text += L", parent " + std::to_wstring(entry.parentPid);
    text += L")";
    return text;
}

static std::wstring FlattenSingleLine(const std::wstring& text)
{
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'\r') {
            if (i + 1 < text.size() && text[i + 1] == L'\n')
                ++i;
            out += L"\\n";
        }
        else if (c == L'\n') {
            out += L"\\n";
        }
        else {
            out.push_back(c);
        }
    }
    return out;
}

static std::wstring ProcessCommandText(const ProcessTreeEntry& entry)
{
    if (!entry.commandLine.empty())
        return L"command: " + FlattenSingleLine(entry.commandLine);
    if (!entry.path.empty())
        return L"image: " + entry.path + L" (command line unavailable)";
    return L"(command line unavailable)";
}

// One-line identity for a process: image, PID, parent PID and full start
// command. Used by both the live child tracker and the close/termination log so
// the same process is described the same way in both places.
static std::wstring ProcessTreeLine(const ProcessTreeEntry& entry)
{
    return ProcessDisplayName(entry) + L" | " + ProcessCommandText(entry);
}

static void LogProcessTree(const wchar_t* label, DWORD rootPid, bool includeRoot,
                           const std::vector<ProcessTreeEntry>& tree)
{
    const wchar_t* name = (label && *label) ? label : L"process";
    if (tree.empty()) {
        EmitLog(std::wstring(L"> No live ") + name +
                L" processes found under PID " + std::to_wstring(rootPid) + L".");
        return;
    }

    EmitLog(std::wstring(L"> ") + name + L" process tree (root PID " +
            std::to_wstring(rootPid) + L"; " + std::to_wstring(tree.size()) +
            L" live process(es)):");

    for (const auto& entry : tree) {
        const int depth = includeRoot ? entry.depth
                                      : (entry.depth > 0 ? entry.depth - 1 : 0);
        EmitLog(L"    " + std::wstring((size_t)depth * 2, L' ') + L"- " +
                ProcessTreeLine(entry));
    }
}

// Terminates every live descendant of rootPid (and optionally rootPid itself).
// Repeats a few times so children spawned while the tree is being torn down are
// caught too. Each termination is verified against the process handle, and a
// final fresh snapshot reports anything that survived.
static ProcessCleanupResult KillProcessTree(DWORD rootPid, bool includeRoot,
                                            const wchar_t* reason)
{
    ProcessCleanupResult result;
    if (!rootPid)
        return result;

    const wchar_t* label = (reason && *reason) ? reason : L"process";
    EmitLog(std::wstring(L"> Preparing to terminate the ") + label +
            L" process tree (root PID " + std::to_wstring(rootPid) + L")...");

    std::vector<DWORD> terminatedPids;
    bool loggedTree = false;

    for (int pass = 0; pass < 3; ++pass) {
        const std::vector<ProcessTreeEntry> tree =
            SnapshotProcessTree(rootPid, includeRoot);
        if (tree.empty()) {
            if (!loggedTree) {
                EmitLog(std::wstring(L"> No live ") + label +
                        L" process found under PID " + std::to_wstring(rootPid) +
                        L".");
            }
            break;
        }

        if (!loggedTree) {
            result.initial = (int)tree.size();
            LogProcessTree(label, rootPid, includeRoot, tree);
            loggedTree = true;
        }
        else {
            EmitLog(std::wstring(L"! ") + label + L" cleanup pass " +
                    std::to_wstring(pass + 1) + L": " +
                    std::to_wstring(tree.size()) +
                    L" process(es) still alive; retrying.");
            LogProcessTree(label, rootPid, includeRoot, tree);
        }

        // Deepest processes first so a parent cannot respawn children while we
        // are still walking the tree.
        for (auto it = tree.rbegin(); it != tree.rend(); ++it) {
            const ProcessTreeEntry& entry = *it;

            if (!IsProcessAlive(entry.pid)) {
                EmitLog(L"+ Child process already exited: " +
                        ProcessTreeLine(entry) + L".");
                continue;
            }

            HANDLE process = OpenProcess(
                PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                FALSE, entry.pid);
            if (!process) {
                const DWORD error = GetLastError();
                EmitLog(L"! Could not open child process " + ProcessTreeLine(entry) +
                        L" for termination (error " + std::to_wstring(error) +
                        L"); process is still running.");
                continue;
            }

            const BOOL terminated = TerminateProcess(process, 1);
            const DWORD terminateError = terminated ? 0 : GetLastError();
            if (terminated)
                WaitForSingleObject(process, 2000);

            DWORD code = 0;
            const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
                               GetExitCodeProcess(process, &code) &&
                               code == STILL_ACTIVE;
            if (!alive) {
                if (terminated) {
                    EmitLog(L"+ Child process terminated: " +
                            ProcessTreeLine(entry) + L"; verified gone.");
                }
                else {
                    EmitLog(L"+ Child process already exited: " +
                            ProcessTreeLine(entry) +
                            L" before termination completed.");
                }
                if (std::find(terminatedPids.begin(), terminatedPids.end(),
                              entry.pid) == terminatedPids.end()) {
                    terminatedPids.push_back(entry.pid);
                }
            }
            else {
                EmitLog(L"! Child process still running after terminate attempt: " +
                        ProcessTreeLine(entry) + L" (TerminateProcess error " +
                        std::to_wstring(terminateError) + L").");
            }

            CloseHandle(process);
        }

        if (pass < 2)
            Sleep(200);
    }

    const std::vector<ProcessTreeEntry> remaining =
        SnapshotProcessTree(rootPid, includeRoot);
    result.terminated = (int)terminatedPids.size();
    result.survived = (int)remaining.size();

    if (remaining.empty()) {
        EmitLog(std::wstring(L"+ Process tree cleanup verified: no ") + label +
                L" process remains under PID " + std::to_wstring(rootPid) +
                L" (" + std::to_wstring(result.terminated) + L" terminated).");
    }
    else {
        EmitLog(std::wstring(L"x Process tree cleanup incomplete for ") + label +
                L" (root PID " + std::to_wstring(rootPid) + L"): " +
                std::to_wstring(remaining.size()) +
                L" process(es) still alive after " +
                std::to_wstring(result.terminated) + L" termination(s):");
        for (const auto& entry : remaining) {
            EmitLog(L"x   - " + ProcessDisplayName(entry) + L" | " +
                    ProcessCommandText(entry));
            result.survivors.push_back(ProcessDisplayName(entry));
        }
    }

    return result;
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

