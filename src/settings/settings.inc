// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

static std::wstring SettingsFile()
{
    std::wstring dir = ExeDirectory();
    if (dir.empty())
        return L"";
    return dir + L"\\settings.ini";
}

static const wchar_t* RouteSettingValue(int route)
{
    switch (route) {
    case kRouteWireGuardV4: return L"wireguard-ipv4";
    case kRouteWireGuardV6: return L"wireguard-ipv6";
    case kRouteWarpV4:      return L"cloudflare-ipv4";
    case kRouteWarpV6:      return L"cloudflare-ipv6";
    case kRouteByop:        return L"byop";
    default:                return L"wireguard-ipv6";
    }
}

static void SaveSettings()
{
    std::lock_guard<std::recursive_mutex> settingsLock(g_settingsMutex);
    std::wstring file = SettingsFile();
    if (file.empty())
        return;
    std::wstring exePath;
    std::wstring cliPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        exePath = g_openCodePath;
        cliPath = g_cliPath;
    }
    if (!exePath.empty())
        WritePrivateProfileStringW(L"general", L"exePath", exePath.c_str(), file.c_str());
    if (!cliPath.empty())
        WritePrivateProfileStringW(L"general", L"cliPath", cliPath.c_str(), file.c_str());
    WritePrivateProfileStringW(L"general", L"app",
        g_cliMode.load() ? L"cli" : L"desktop", file.c_str());
    WritePrivateProfileStringW(L"general", L"route",
        RouteSettingValue(g_selectedRoute.load()), file.c_str());
    WritePrivateProfileStringW(L"general", L"verbose",
        g_verbose ? L"true" : L"false", file.c_str());
    if (!g_noProxyExtra.empty())
        WritePrivateProfileStringW(L"general", L"no_proxy",
            g_noProxyExtra.c_str(), file.c_str());
    if (!g_wireGuardConfig.empty())
        WritePrivateProfileStringW(L"wireguard", L"config", g_wireGuardConfig.c_str(), file.c_str());
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        WritePrivateProfileStringW(L"wireguard", L"select",
            g_wireGuardSelection.c_str(), file.c_str());
    }
    if (!g_wireGuardRandomize.empty())
        WritePrivateProfileStringW(L"wireguard", L"randomize", g_wireGuardRandomize.c_str(), file.c_str());
    WritePrivateProfileStringW(L"byop", L"proxy", g_byopProxy.c_str(), file.c_str());
    WritePrivateProfileStringW(L"byop", L"list", g_byopList.c_str(), file.c_str());
    EmitVerbose(L"> Settings saved to " + file +
                L": app=" + (g_cliMode.load() ? std::wstring(L"cli")
                                               : std::wstring(L"desktop")) +
                L"; route=" + RouteSettingValue(g_selectedRoute.load()) +
                L"; verbose=" + (g_verbose ? L"true" : L"false") +
                L"; select=" + WireGuardSelectionLabel() +
                L"; BYOP=" + (g_byopProxy.empty() ? L"list" : L"explicit proxy") +
                L".");
}

static void LoadSettings()
{
    std::lock_guard<std::recursive_mutex> settingsLock(g_settingsMutex);
    std::wstring file = SettingsFile();
    if (file.empty())
        return;

    std::vector<wchar_t> buf(32768, L'\0');
    GetPrivateProfileStringW(L"general", L"exePath", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring exePath = buf.data();
    if (!exePath.empty())
        g_openCodePath = exePath;

    GetPrivateProfileStringW(L"general", L"cliPath", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring cliPath = TrimSpaces(buf.data());
    if (!cliPath.empty())
        g_cliPath = cliPath;

    GetPrivateProfileStringW(L"general", L"app", L"desktop", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring app = TrimSpaces(buf.data());
    g_cliMode = (_wcsicmp(app.c_str(), L"cli") == 0);

    GetPrivateProfileStringW(L"general", L"route", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring route = TrimSpaces(buf.data());
    if (_wcsicmp(route.c_str(), L"cloudflare-ipv4") == 0)
        g_selectedRoute.store(kRouteWarpV4);
    else if (_wcsicmp(route.c_str(), L"cloudflare-ipv6") == 0 ||
             _wcsicmp(route.c_str(), L"cloudflare") == 0 ||
             _wcsicmp(route.c_str(), L"warp") == 0)
        g_selectedRoute.store(kRouteWarpV6);
    else if (_wcsicmp(route.c_str(), L"wireguard-ipv4") == 0)
        g_selectedRoute.store(kRouteWireGuardV4);
    else if (_wcsicmp(route.c_str(), L"wireguard-ipv6") == 0 ||
             _wcsicmp(route.c_str(), L"wireguard") == 0 ||
             _wcsicmp(route.c_str(), L"wg") == 0)
        g_selectedRoute.store(kRouteWireGuardV6);
    else if (_wcsicmp(route.c_str(), L"byop") == 0)
        g_selectedRoute.store(kRouteByop);

    GetPrivateProfileStringW(L"general", L"verbose", L"true", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    std::wstring verbose = TrimSpaces(buf.data());
    g_verbose = !(_wcsicmp(verbose.c_str(), L"false") == 0 ||
                  _wcsicmp(verbose.c_str(), L"0") == 0 ||
                  _wcsicmp(verbose.c_str(), L"off") == 0 ||
                  _wcsicmp(verbose.c_str(), L"no") == 0);

    GetPrivateProfileStringW(L"general", L"no_proxy", L"", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    g_noProxyExtra = TrimSpaces(buf.data());

    GetPrivateProfileStringW(L"wireguard", L"config", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring wgConfig = TrimSpaces(buf.data());
    if (!wgConfig.empty())
        g_wireGuardConfig = wgConfig;

    GetPrivateProfileStringW(L"wireguard", L"select", L"random", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    std::wstring select = TrimSpaces(buf.data());
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        g_wireGuardSelection = select.empty() ? L"random" : select;
        g_wireGuardActiveConfig.clear();
    }

    GetPrivateProfileStringW(L"wireguard", L"randomize", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring randomize = TrimSpaces(buf.data());
    // A "PASTE_..." value is the placeholder written when no PostUp/PostDown
    // block was found. Keep it in the file for the user to edit, but do not
    // treat it as a block.
    if (!randomize.empty() && !IsWireGuardBlockPlaceholder(randomize))
        g_wireGuardRandomize = randomize;

    GetPrivateProfileStringW(L"byop", L"proxy", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    g_byopProxy = TrimSpaces(buf.data());

    GetPrivateProfileStringW(L"byop", L"list", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    g_byopList = TrimSpaces(buf.data());

    // Resolved settings snapshot: value plus where it came from. This is what
    // makes "why did it pick that route?" answerable from the log alone.
    const bool fromFile = FileExists(file);
    LOG_DEBUG(L"Settings source: " +
              (fromFile ? file : std::wstring(L"(defaults, no settings.ini)")) + L".");
    LOG_DEBUG(L"Resolved settings: app=" +
              (g_cliMode.load() ? std::wstring(L"cli") : std::wstring(L"desktop")) +
              L", route=" +
              std::wstring(RouteSettingValue(g_selectedRoute.load())) + L", verbose=" +
              (g_verbose ? L"true" : L"false") + L", select=" +
              WireGuardSelectionLabel() + L", randomize=" +
              (g_wireGuardRandomize.empty() ? std::wstring(L"(none)")
                                            : g_wireGuardRandomize) +
              L", byop=" +
              (g_byopProxy.empty() ? (g_byopList.empty() ? L"list (default)" : L"list")
                                   : L"explicit proxy") +
              L", no_proxy_extra=" +
              (g_noProxyExtra.empty() ? std::wstring(L"(none)") : g_noProxyExtra) + L".");
    if (!fromFile)
        LOG_DEBUG(L"All settings came from built-in defaults.");
}

// The saved mode must describe the app that was really used. A stale app=cli
// from an older build should not override a desktop app that is already running
// (for example one started from the Start menu), and Desktop is the default when
// the CLI is not installed at all.
static void ReconcileSavedAppMode()
{
    if (!g_cliMode.load())
        return;

    const std::wstring desktop = DetectOpenCodeDesktop();
    const std::wstring cli = DetectOpenCodeCli();
    DWORD desktopPid = 0;
    const bool desktopRunning = !desktop.empty() &&
                                FindRunningDesktopApp(desktop, &desktopPid);
    const bool cliMissing = cli.empty();

    if (!desktopRunning && !(cliMissing && !desktop.empty()))
        return;

    g_cliMode.store(false);
    SaveSettings();
    EmitLog(desktopRunning
                ? L"> App mode: OpenCode Desktop is already running; "
                  L"the saved mode is now Desktop."
                : L"> App mode: the CLI is not installed; "
                  L"falling back to OpenCode Desktop.");
}

