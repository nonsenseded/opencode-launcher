// ---------------------------------------------------------------------------
// Tool discovery
// ---------------------------------------------------------------------------

static bool FindOpenCodeDesktopIn(const std::wstring& dir, std::wstring& found)
{
    if (dir.empty())
        return false;
    std::wstring candidate = dir + L"\\OpenCode.exe";
    if (FileExists(candidate)) {
        found = candidate;
        return true;
    }
    return false;
}

// The desktop app is an Electron build. Its installer places OpenCode.exe in
// %LOCALAPPDATA%\Programs\ai.opencode.desktop, but the other common layouts
// and an explicit settings.ini path are accepted too.
static std::wstring DetectOpenCodeDesktop()
{
    if (!g_openCodePath.empty() && FileExists(g_openCodePath))
        return g_openCodePath;

    std::wstring lad  = GetEnv(L"LOCALAPPDATA");
    std::wstring pf   = GetEnv(L"ProgramFiles");
    std::wstring pf86 = GetEnv(L"ProgramFiles(x86)");

    const std::wstring direct[] = {
        lad + L"\\Programs\\ai.opencode.desktop",
        lad + L"\\Programs\\opencode",
        lad + L"\\Programs\\OpenCode",
        pf + L"\\ai.opencode.desktop",
        pf86 + L"\\ai.opencode.desktop"
    };
    for (const std::wstring& dir : direct) {
        std::wstring found;
        if (FindOpenCodeDesktopIn(dir, found))
            return found;
    }

    if (!lad.empty()) {
        std::wstring pattern = lad + L"\\Programs\\*";
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    continue;
                if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
                    continue;
                std::wstring found;
                if (FindOpenCodeDesktopIn(lad + L"\\Programs\\" + data.cFileName, found)) {
                    FindClose(find);
                    return found;
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }

    const std::wstring roots[] = { pf, pf86 };
    for (const std::wstring& root : roots) {
        if (root.empty())
            continue;
        std::wstring pattern = root + L"\\*";
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                continue;
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
                continue;
            std::wstring found;
            if (FindOpenCodeDesktopIn(root + L"\\" + data.cFileName, found)) {
                FindClose(find);
                return found;
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }

    return L"";
}

static std::wstring ParentDirectory(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

static bool EndsWithNoCase(const std::wstring& text, const wchar_t* suffix)
{
    const size_t n = wcslen(suffix);
    return text.size() >= n &&
           _wcsicmp(text.c_str() + text.size() - n, suffix) == 0;
}

static std::wstring DetectNpm()
{
    std::wstring npm = FindOnPath(L"npm.cmd");
    if (!npm.empty())
        return npm;

    std::wstring pf = GetEnv(L"ProgramFiles");
    if (!pf.empty()) {
        npm = pf + L"\\nodejs\\npm.cmd";
        if (FileExists(npm))
            return npm;
    }
    return L"";
}

// The CLI may come from the portable winget package, a global npm install, the
// desktop app's bundled opencode-cli.exe, or a copy next to the launcher. The
// npm entry point is a .cmd shim, so prefer the real executable behind it.
static std::wstring DetectOpenCodeCli()
{
    std::wstring lad = GetEnv(L"LOCALAPPDATA");
    std::wstring appdata = GetEnv(L"APPDATA");

    std::wstring candidates[] = {
        FindOnPath(L"opencode.exe"),
        lad + L"\\Microsoft\\WinGet\\Links\\opencode.exe",
        appdata + L"\\npm\\node_modules\\@opencode\\cli\\bin\\opencode.exe",
    };
    for (const std::wstring& candidate : candidates) {
        if (FileExists(candidate))
            return candidate;
    }

    // The portable winget package is extracted under Packages\<id>_<source>
    // and only adds that folder to PATH. A launcher that is already running
    // keeps its old environment, so look in the package folder as well.
    if (!lad.empty()) {
        std::wstring packages = lad + L"\\Microsoft\\WinGet\\Packages";
        std::wstring pattern = packages + L"\\Anomaly.OpenCode_*";
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    continue;
                std::wstring candidate =
                    packages + L"\\" + data.cFileName + L"\\opencode.exe";
                if (FileExists(candidate)) {
                    FindClose(find);
                    return candidate;
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }

    // The desktop app ships the same CLI used for its background service.
    std::wstring desktop = DetectOpenCodeDesktop();
    if (!desktop.empty()) {
        std::wstring bundled = ParentDirectory(desktop) +
                               L"\\resources\\opencode-cli.exe";
        if (FileExists(bundled))
            return bundled;
    }

    std::wstring exeDir = ExeDirectory();
    if (!exeDir.empty()) {
        const wchar_t* names[] = { L"opencode.exe", L"opencode-cli.exe" };
        for (const wchar_t* name : names) {
            std::wstring candidate = exeDir + L"\\" + name;
            if (FileExists(candidate))
                return candidate;
        }
    }

    // Last resort: the npm shim itself. The launcher starts .cmd files through
    // cmd.exe, so the terminal window still opens normally.
    std::wstring shim = appdata + L"\\npm\\opencode.cmd";
    if (FileExists(shim))
        return shim;

    return L"";
}

static std::wstring DetectWarp()
{
    std::wstring pf   = GetEnv(L"ProgramFiles");
    std::wstring pf86 = GetEnv(L"ProgramFiles(x86)");
    std::wstring lad  = GetEnv(L"LOCALAPPDATA");

    std::wstring candidates[] = {
        pf   + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe",
        pf86 + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe",
        lad  + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe",
        lad  + L"\\Programs\\Cloudflare\\Cloudflare WARP\\warp-cli.exe"
    };

    for (const std::wstring& path : candidates) {
        if (FileExists(path))
            return path;
    }
    return FindOnPath(L"warp-cli.exe");
}

