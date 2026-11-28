// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int APIENTRY wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int)
{
    EnableDarkModeForProcess();

    // A crash must still leave a trail: the handlers write straight to the log
    // handle and flush before the process goes away.
    SetUnhandledExceptionFilter(LogUnhandledExceptionFilter);
    std::set_terminate(LogTerminateHandler);
    ParseLoggingArgs();
    if (g_logSelfTest)
        return RunLoggingSelfTest();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Load the version 6 common controls declared by the application manifest
    // so the native controls in the import dialog use the modern dark theme.
    INITCOMMONCONTROLSEX commonControls{};
    commonControls.dwSize = sizeof(commonControls);
    commonControls.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&commonControls);

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // One launcher per desktop. Two instances would each own a tunnel and a
    // PAC server and would tear down the other's on close, which looks exactly
    // like the proxy dying at random.
    HANDLE singleInstance = CreateMutexW(
        nullptr, FALSE, L"Local\\OpenCodeLauncher.SingleInstance");
    if (singleInstance && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"OpenCodeLauncherWindow", nullptr);
        if (existing) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(singleInstance);
        CoUninitialize();
        WSACleanup();
        return 0;
    }

    LoadSettings();
    ResolveLogging();
    MigrateLegacyBlockState();
    ReconcileSavedAppMode();
    // Local file scan only: make the panel show the real app path immediately
    // instead of "Auto-detect" until the first Start.
    {
        std::wstring detected = g_cliMode.load() ? DetectOpenCodeCli()
                                                 : DetectOpenCodeDesktop();
        if (!detected.empty()) {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            if (g_cliMode.load())
                g_cliPath = detected;
            else
                g_openCodePath = detected;
        }
    }
    EnsureWireGuardConfigTemplate();
    g_scale = FitScaleToSystem();

    g_bgBrush = CreateSolidBrush(RGB(15, 15, 15));
    g_borderBrush = CreateSolidBrush(RGB(42, 42, 42));

    BuildFonts();
    g_icon = MakeAppIcon();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = g_icon;
    wc.hIconSm = g_icon;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"OpenCodeLauncherWindow";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT windowRect{ 0, 0, (LONG)(kClientW * g_scale), (LONG)(kClientH * g_scale) };
    AdjustWindowRectEx(&windowRect, style, FALSE, 0);

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int width = windowRect.right - windowRect.left;
    int height = windowRect.bottom - windowRect.top;
    int x = work.left + ((work.right - work.left) - width) / 2;
    int y = work.top + ((work.bottom - work.top) - height) / 2;

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"OpenCode Launcher", style,
                                x, y, width, height,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        if (g_icon) DestroyIcon(g_icon);
        if (g_buttonFont) DeleteObject(g_buttonFont);
        if (g_statusFont) DeleteObject(g_statusFont);
        if (g_titleFont) DeleteObject(g_titleFont);
        if (g_bodyFont) DeleteObject(g_bodyFont);
        if (g_labelFont) DeleteObject(g_labelFont);
        if (g_logFont) DeleteObject(g_logFont);
        if (g_markFont) DeleteObject(g_markFont);
        DeleteObject(g_bgBrush);
        DeleteObject(g_borderBrush);
        if (singleInstance) CloseHandle(singleInstance);
        CoUninitialize();
        WSACleanup();
        return 1;
    }

    g_main = hwnd;

    ApplyDarkControlTheme(hwnd);

    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))))
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));

    EmitLog(L"OpenCode Launcher");
    EmitLog(L"OpenCode with five routes: Cloudflare IPv4/IPv6, WireGuard IPv4/IPv6, BYOP.");
    EmitLog(L"Change IP re-rolls the tunnel on the same local port, so the app never restarts.");
    EmitLog(L"Activity is written to log\\latest.log next to the executable.");
    EmitVerbose(L"> Launcher command line: " + std::wstring(GetCommandLineW()));
    EmitVerbose(L"> Launcher PID: " + std::to_wstring(GetCurrentProcessId()) +
                L"; elevated: " + (IsProcessElevated() ? L"yes" : L"no") + L".");
    EmitVerbose(L"> Working directory: " + CurrentDirectoryText());
    EmitVerbose(L"> Executable directory: " + ExeDirectory());
    EmitLog(L"> Settings file: " + SettingsFile());
    EmitLog(L"> Activity log: " + ExeDirectory() + L"\\log\\latest.log");
    EmitLog(L"> Used-/64 state: " + BlockStateFile(false));
    EmitLog(L"> Used-IP state: " + BlockStateFile(true));
    {
        std::vector<WireGuardConfigEntry> configs = ListWireGuardConfigs();
        EmitLog(L"> WireGuard config folder: " + WireGuardConfigDir());
        EmitLog(L"> WireGuard configs found: " +
                std::to_wstring(configs.size()) +
                (configs.empty() ? L" (add .conf files to the folder)" : L""));
        for (const WireGuardConfigEntry& entry : configs) {
            EmitVerbose(L"> WireGuard config file: " + entry.name +
                        (entry.usable ? L"" : L" (template, skipped by random selection)"));
        }
    }
    EmitLog(L"> Selected route: " + std::wstring(RouteName(g_selectedRoute.load())) +
            L", unique address per UTC day: always on");
    EmitVerbose(L"> Verbose logging: " + std::wstring(g_verbose ? L"on" : L"off") +
                L" ([general] verbose in settings.ini).");
    EmitVerbose(L"> Settings: " +
                (FileExists(SettingsFile()) ? SettingsFile() : std::wstring(L"(defaults, no settings.ini)")));
    EmitVerbose(L"> WireGuard config: " +
                (g_wireGuardConfig.empty() ? std::wstring(L"(auto-detect)")
                                           : g_wireGuardConfig) +
                L"; select: " + WireGuardSelectionLabel() +
                L"; randomize: " +
                (g_wireGuardRandomize.empty() ? std::wstring(L"(none)")
                                              : g_wireGuardRandomize) +
                L"; uniqueness: always on; BYOP: " +
                (g_byopProxy.empty() ? (g_byopList.empty() ? L"list (default)"
                                                           : L"list")
                                     : L"explicit proxy") + L".");
    {
        std::wstring envConfig = GetEnv(L"OPENCODE_WIREGUARD_CONFIG");
        if (!envConfig.empty())
            EmitVerbose(L"> OPENCODE_WIREGUARD_CONFIG override: " + envConfig);
    }
    {
        std::wstring exePath;
        std::wstring cliPath;
        {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            exePath = g_openCodePath;
            cliPath = g_cliPath;
        }
        EmitLog(L"> App mode: " +
                std::wstring(g_cliMode.load() ? L"OpenCode CLI" : L"OpenCode Desktop"));
        EmitVerbose(exePath.empty()
                        ? L"> Desktop path: not detected yet."
                        : L"> Desktop path: " + exePath);
        EmitVerbose(cliPath.empty()
                        ? L"> CLI path: not detected yet."
                        : L"> CLI path: " + cliPath);
    }
    EmitVerbose(L"> Window scale: " + std::to_wstring(g_scale) + L".");
    LogSessionHeader();
    EmitLog(L"");
    EmitLog(g_cliMode.load()
                ? L"Press Start to prepare the tunnel and launch the OpenCode CLI."
                : L"Press Start to prepare the tunnel and launch the desktop app.");

    g_statusText = g_cliMode.load()
        ? L"Ready. Press Start to launch the OpenCode CLI."
        : L"Ready. Press Start to launch OpenCode Desktop.";
    EmitVerbose(L"> Status: " + g_statusText);
    UpdateUiState(hwnd);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetFocus(g_start);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    StopDesktopApp(false);
    StopWireGuardProxy();
    StopByopRelay();

    if (!g_logShutdown.load()) {
        LogFinalSummary(L"message loop exited", (int)msg.wParam);
        LogShutdown();
    }
    g_closing.store(true);

    if (g_buttonFont) DeleteObject(g_buttonFont);
    if (g_statusFont) DeleteObject(g_statusFont);
    if (g_titleFont) DeleteObject(g_titleFont);
    if (g_bodyFont) DeleteObject(g_bodyFont);
    if (g_labelFont) DeleteObject(g_labelFont);
    if (g_logFont) DeleteObject(g_logFont);
    if (g_markFont) DeleteObject(g_markFont);
    DeleteObject(g_bgBrush);
    DeleteObject(g_borderBrush);
    if (g_icon) DestroyIcon(g_icon);

    if (!g_logShutdown.load()) {
        LogFinalSummary(L"message loop exited", (int)msg.wParam);
        LogShutdown();
    }

    if (singleInstance) CloseHandle(singleInstance);
    CoUninitialize();
    WSACleanup();
    return (int)msg.wParam;
}

