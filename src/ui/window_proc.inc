// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------

// Owner-drawn buttons get a hover state so they feel responsive. The hover
// flag lives on the window itself and is only used while painting.
static const wchar_t kHoverProp[] = L"OpenCodeLauncherHover";
static WNDPROC g_buttonOldProc = nullptr;

static LRESULT CALLBACK ButtonSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_MOUSEMOVE:
        if (!GetPropW(hwnd, kHoverProp)) {
            SetPropW(hwnd, kHoverProp, (HANDLE)1);
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        {
            TRACKMOUSEEVENT track{};
            track.cbSize = sizeof(track);
            track.dwFlags = TME_LEAVE;
            track.hwndTrack = hwnd;
            TrackMouseEvent(&track);
        }
        break;
    case WM_MOUSELEAVE:
        if (GetPropW(hwnd, kHoverProp)) {
            RemovePropW(hwnd, kHoverProp);
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        break;
    }
    return CallWindowProcW(g_buttonOldProc, hwnd, msg, wParam, lParam);
}

static void InstallButtonStyle(HWND button)
{
    if (!button)
        return;
    if (!g_buttonOldProc) {
        g_buttonOldProc = (WNDPROC)SetWindowLongPtrW(button, GWLP_WNDPROC,
                                                    (LONG_PTR)ButtonSubclassProc);
    } else {
        SetWindowLongPtrW(button, GWLP_WNDPROC, (LONG_PTR)ButtonSubclassProc);
    }
}

// Shared flat-button painting for the main toolbar and the import dialog.
static void PaintLauncherButton(const DRAWITEMSTRUCT& item, bool primary)
{
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool hover = !disabled &&
                       GetPropW(item.hwndItem, kHoverProp) != nullptr;

    COLORREF fill, border, text;
    if (disabled) {
        fill = RGB(19, 19, 19);
        border = RGB(34, 34, 34);
        text = RGB(96, 96, 96);
    }
    else if (primary) {
        fill = pressed ? RGB(48, 48, 48)
                       : hover ? RGB(64, 64, 64) : RGB(52, 52, 52);
        border = hover ? RGB(132, 132, 132) : RGB(104, 104, 104);
        text = RGB(245, 245, 245);
    }
    else {
        fill = pressed ? RGB(14, 14, 14)
                       : hover ? RGB(40, 40, 40) : RGB(25, 25, 25);
        border = hover ? RGB(84, 84, 84) : RGB(54, 54, 54);
        text = pressed ? RGB(210, 210, 210) : RGB(232, 232, 232);
    }

    RECT rc = item.rcItem;
    FillRect(item.hDC, &rc, g_bgBrush);

    // Sharp, square buttons: solid fill plus a one pixel outline.
    HBRUSH fillBrush = CreateSolidBrush(fill);
    FillRect(item.hDC, &rc, fillBrush);
    DeleteObject(fillBrush);

    HBRUSH borderBrush = CreateSolidBrush(border);
    FrameRect(item.hDC, &rc, borderBrush);
    DeleteObject(borderBrush);

    wchar_t label[128]{};
    GetWindowTextW(item.hwndItem, label, 128);

    RECT textRect = rc;
    if (pressed && !disabled)
        OffsetRect(&textRect, 0, Scale(1));

    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, text);
    HFONT font = (HFONT)SendMessageW(item.hwndItem, WM_GETFONT, 0, 0);
    HGDIOBJ oldFont = SelectObject(item.hDC, font);
    DrawTextW(item.hDC, label, -1, &textRect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);
    SelectObject(item.hDC, oldFont);

    if (item.itemState & ODS_FOCUS) {
        RECT focus = rc;
        InflateRect(&focus, -Scale(3), -Scale(3));
        HBRUSH focusBrush = CreateSolidBrush(primary ? RGB(110, 110, 110)
                                                     : RGB(96, 96, 96));
        FrameRect(item.hDC, &focus, focusBrush);
        DeleteObject(focusBrush);
    }
}

// Opt the process into the Windows dark-mode visuals. The route picker is our
// own painted popup, but this still keeps the remaining native chrome dark.
// The uxtheme entry points are undocumented but stable since Windows 10 1809.
static void EnableDarkModeForProcess()
{
    HMODULE uxtheme = LoadLibraryW(L"uxtheme.dll");
    if (!uxtheme)
        return;

    using SetPreferredAppModeFn = int(WINAPI*)(int);
    auto setMode = (SetPreferredAppModeFn)GetProcAddress(
        uxtheme, MAKEINTRESOURCEA(135));
    if (setMode)
        setMode(2); // ForceDark

    using FlushMenuThemesFn = void(WINAPI*)();
    auto flush = (FlushMenuThemesFn)GetProcAddress(uxtheme, MAKEINTRESOURCEA(136));
    if (flush)
        flush();
}

// Dark window chrome comes from the DarkMode_Explorer theme; without it some
// native pieces stay light even in a dark app.
static void ApplyDarkControlTheme(HWND hwnd)
{
    if (!hwnd)
        return;

    HMODULE uxtheme = GetModuleHandleW(L"uxtheme.dll");
    if (!uxtheme)
        return;

    using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);
    auto allow = (AllowDarkModeForWindowFn)GetProcAddress(
        uxtheme, MAKEINTRESOURCEA(133));
    if (allow)
        allow(hwnd, TRUE);

    // Newer Windows 11 builds can propagate the dark theme to children (and
    // their non-client scrollbars) from one parent opt-in.
    using AllowDarkModeWithParentFn = BOOL(WINAPI*)(HWND, BOOL);
    auto allowWithParent = (AllowDarkModeWithParentFn)GetProcAddress(
        uxtheme, MAKEINTRESOURCEA(145));
    if (allowWithParent)
        allowWithParent(hwnd, TRUE);

    // Edit and combo controls use the CFD dark theme; other controls use the
    // Explorer dark theme. Sending WM_THEMECHANGED makes comctl32 reopen its
    // theme handle so the new theme is actually used.
    wchar_t className[64]{};
    GetClassNameW(hwnd, className, 64);
    const wchar_t* theme = L"DarkMode_Explorer";
    if (_wcsicmp(className, L"Edit") == 0 ||
        _wcsicmp(className, L"ComboBox") == 0)
        theme = L"DarkMode_CFD";

    SetWindowTheme(hwnd, theme, nullptr);
    SendMessageW(hwnd, WM_THEMECHANGED, 0, 0);
}

// Cached back buffer for the custom-painted panel. The activity log repaints on
// every wheel tick; drawing into an offscreen bitmap and blitting it in one go
// avoids the flicker and tearing of direct-to-screen painting.
static HDC g_backDc = nullptr;
static HBITMAP g_backBitmap = nullptr;
static HBITMAP g_backDefaultBitmap = nullptr;
static int g_backWidth = 0;
static int g_backHeight = 0;

static HDC AcquireBackBuffer(HDC reference, int width, int height)
{
    if (!reference || width <= 0 || height <= 0)
        return nullptr;
    if (!g_backDc)
        g_backDc = CreateCompatibleDC(reference);
    if (!g_backDc)
        return nullptr;

    if (g_backBitmap && g_backWidth == width && g_backHeight == height)
        return g_backDc;

    HBITMAP bitmap = CreateCompatibleBitmap(reference, width, height);
    if (!bitmap)
        return nullptr;

    HBITMAP previous = (HBITMAP)SelectObject(g_backDc, bitmap);
    if (g_backBitmap) {
        DeleteObject(g_backBitmap);
    }
    else {
        // Keep the DC's original 1x1 bitmap so it can be restored on shutdown.
        g_backDefaultBitmap = previous;
    }
    g_backBitmap = bitmap;
    g_backWidth = width;
    g_backHeight = height;
    return g_backDc;
}

static void ReleaseBackBuffer()
{
    if (!g_backDc)
        return;
    if (g_backBitmap) {
        if (g_backDefaultBitmap)
            SelectObject(g_backDc, g_backDefaultBitmap);
        DeleteObject(g_backBitmap);
        g_backBitmap = nullptr;
    }
    DeleteDC(g_backDc);
    g_backDc = nullptr;
    g_backWidth = 0;
    g_backHeight = 0;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);

        g_start = CreateWindowExW(0, L"BUTTON", L"Start",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_START, inst, nullptr);
        g_changeIp = CreateWindowExW(0, L"BUTTON", L"Change IP",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_CHANGE_IP, inst, nullptr);
        g_stop = CreateWindowExW(0, L"BUTTON", L"Stop",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_STOP, inst, nullptr);
        g_routeButton = CreateWindowExW(0, L"BUTTON", L"Route: WireGuard IPv6",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_ROUTE, inst, nullptr);
        g_configButton = CreateWindowExW(0, L"BUTTON", L"Config: Random",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_CONFIG, inst, nullptr);
        g_appButton = CreateWindowExW(0, L"BUTTON", L"App: Desktop",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_APP_MODE, inst, nullptr);

        // The activity console is painted directly on the panel, so there is no
        // child edit control to keep in sync with the log.

        UpdateRouteButtonText();
        UpdateConfigButtonText();
        UpdateAppButtonText();
        g_status = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX |
                SS_ENDELLIPSIS,
            0, 0, 10, 10, hwnd, nullptr, inst, nullptr);

        HWND buttons[] = { g_start, g_changeIp, g_stop, g_routeButton,
                           g_configButton, g_appButton };
        for (HWND button : buttons) {
            if (!button)
                continue;
            SendMessageW(button, WM_SETFONT, (WPARAM)g_buttonFont, TRUE);
            InstallButtonStyle(button);
        }
        if (g_status)
            SendMessageW(g_status, WM_SETFONT, (WPARAM)g_statusFont, TRUE);

        // Never keep the launcher above other windows: it behaves like a
        // normal desktop window even if something set WS_EX_TOPMOST earlier.
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

        LayoutChildren(hwnd);
        SetTimer(hwnd, 1, 1000, nullptr);
        return 0;
    }

    case WM_SIZE:
        CloseRouteMenu();
        CloseConfigMenu();
        LayoutChildren(hwnd);
        return 0;

    case WM_TIMER:
        if (wParam == 1) {
            CheckDesktopAppState();
            MaybeAutoRotate(hwnd);
            LogHeartbeatTick();
            return 0;
        }
        break;

    case WM_ERASEBKGND:
        // The double-buffered WM_PAINT below covers the whole surface in one
        // blit, so erasing first would only add a flash.
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);

        HDC target = AcquireBackBuffer(dc, rc.right, rc.bottom);
        if (!target)
            target = dc;
        FillRect(target, &rc, g_bgBrush);
        PaintPanel(target, g_panelRect);
        if (target != dc)
            BitBlt(dc, 0, 0, rc.right, rc.bottom, target, 0, 0, SRCCOPY);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, RGB(148, 148, 148));
        SetBkColor(dc, RGB(15, 15, 15));
        return (LRESULT)g_bgBrush;
    }

    case WM_MOUSEWHEEL:
        OnLogWheel(hwnd, wParam, lParam);
        return 0;

    case WM_LBUTTONDOWN:
        OnLogMouseDown(hwnd, lParam);
        return 0;

    case WM_MOUSEMOVE:
        OnLogMouseMove(hwnd, lParam);
        return 0;

    case WM_LBUTTONUP:
        OnLogMouseUp(hwnd);
        return 0;

    case WM_MOUSELEAVE:
        if (g_logScrollHover && !g_logScrollDrag) {
            g_logScrollHover = false;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;

    case WM_CAPTURECHANGED:
        if (g_logScrollDrag) {
            g_logScrollDrag = false;
            g_logScrollHover = false;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;

    case WM_DRAWITEM: {
        auto* item = (DRAWITEMSTRUCT*)lParam;
        if (!item)
            break;
        if (item->CtlID != ID_START && item->CtlID != ID_CHANGE_IP &&
            item->CtlID != ID_STOP && item->CtlID != ID_ROUTE &&
            item->CtlID != ID_CONFIG && item->CtlID != ID_APP_MODE)
            break;

        PaintLauncherButton(*item, item->CtlID == ID_START);
        return TRUE;
    }

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_START:
            if (HIWORD(wParam) == BN_CLICKED)
                OnStart(hwnd);
            return 0;
        case ID_CHANGE_IP:
            if (HIWORD(wParam) == BN_CLICKED)
                OnChangeIp(hwnd);
            return 0;
        case ID_STOP:
            if (HIWORD(wParam) == BN_CLICKED)
                OnStop(hwnd);
            return 0;
        case ID_ROUTE:
            if (HIWORD(wParam) == BN_CLICKED)
                OnRouteMenu(hwnd);
            return 0;
        case ID_CONFIG:
            if (HIWORD(wParam) == BN_CLICKED)
                OnConfigMenu(hwnd);
            return 0;
        case ID_APP_MODE:
            if (HIWORD(wParam) == BN_CLICKED)
                OnToggleAppMode(hwnd);
            return 0;
        }
        return 0;

    case WM_APP_BUSY:
        g_busy.store(wParam != 0);
        UpdateUiState(hwnd);
        return 0;

    case WM_APP_STATUS: {
        auto* text = (std::wstring*)lParam;
        if (text) {
            g_statusText = *text;
            delete text;
            if (g_status)
                SetWindowTextW(g_status, g_statusText.c_str());
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;
    }

    case WM_APP_IP: {
        auto* text = (std::wstring*)lParam;
        if (text) {
            g_ipText = *text;
            delete text;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;
    }

    case WM_APP_LOG:
        OnLogAppended();
        return 0;

    case WM_APP_REFRESH:
        UpdateRouteButtonText();
        return 0;

    case WM_DPICHANGED: {
        CloseRouteMenu();
        CloseConfigMenu();
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        g_scale = FitScaleToMonitor((float)HIWORD(wParam) / 96.0f, monitor);
        BuildFonts();
        EmitVerbose(L"> DPI changed: " + std::to_wstring(HIWORD(wParam)) +
                    L" DPI; window scale " + std::to_wstring(g_scale) + L".");

        MONITORINFO info{};
        info.cbSize = sizeof(info);
        RECT work{};
        if (GetMonitorInfoW(monitor, &info))
            work = info.rcWork;
        else
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

        RECT windowRect{ 0, 0, (LONG)(kClientW * g_scale), (LONG)(kClientH * g_scale) };
        DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
        AdjustWindowRectEx(&windowRect, style, FALSE, 0);

        int w = windowRect.right - windowRect.left;
        int h = windowRect.bottom - windowRect.top;
        int x = work.left + ((work.right - work.left) - w) / 2;
        int y = work.top + ((work.bottom - work.top) - h) / 2;

        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        LayoutChildren(hwnd);
        return 0;
    }

    case WM_GETMINMAXINFO: {
        auto* info = (MINMAXINFO*)lParam;
        RECT size{ 0, 0, Scale(820), Scale(320) };
        DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
        AdjustWindowRectEx(&size, style, FALSE, 0);
        info->ptMinTrackSize.x = size.right - size.left;
        info->ptMinTrackSize.y = size.bottom - size.top;
        return 0;
    }

    case WM_CLOSE:
        CloseRouteMenu();
        CloseConfigMenu();
        EmitVerbose(L"> Close requested.");
        LOG_DEBUG(L"Close requested: busy=" +
                  std::wstring(g_busy.load() ? L"yes" : L"no") + L", app=" +
                  (g_cliMode.load() ? L"cli" : L"desktop") + L" " +
                  (g_appRunning.load() ? L"running" : L"stopped") + L".");
        if (g_busy.load() || g_appRunning.load()) {
            std::wstring running = g_cliMode.load()
                ? L"OpenCode CLI is still running. Close it and stop the tunnel?"
                : L"OpenCode Desktop is still running. Close it and stop the tunnel?";
            int answer = MessageBoxW(hwnd,
                g_appRunning.load() ? running.c_str()
                                    : L"Setup is still running. Close anyway?",
                L"OpenCode Launcher", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
            if (answer != IDYES) {
                EmitVerbose(L"> Close cancelled by the user.");
                LOG_DEBUG(L"Close confirmation declined; staying open.");
                return 0;
            }
            EmitVerbose(L"> Close confirmed by the user.");
            LOG_DEBUG(L"Close confirmation accepted; running the full cleanup path.");
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        CloseRouteMenu();
        CloseConfigMenu();
        KillTimer(hwnd, 1);
        // Closing the launcher disables the connection it started: the selected
        // app (desktop or CLI) is closed, the userspace WireGuard proxy is
        // killed, the BYOP relay is stopped and a managed WARP connection is
        // disconnected. Keep logging until the cleanup is done so the log
        // explains the shutdown too.
        EmitLog(L"");
        EmitLog(L"> Launcher closing; cleaning up...");
        LogPhaseMark(L"cleanup");
        EmitVerbose(std::wstring(L"> Cleanup state: app=") +
                    (g_cliMode.load() ? L"cli" : L"desktop") + L" " +
                    (g_appRunning.load() ? L"running" : L"not running") +
                    L"; wireproxy " + (g_wireProxyRunning.load() ? L"running" : L"stopped") +
                    L"; BYOP relay " + (g_byopRunning.load() ? L"running" : L"stopped") +
                    L"; managed WARP " + (g_warpManaged.load() ? L"on" : L"off") + L".");
        const ULONGLONG cleanupStart = GetTickCount64();
        StopDesktopApp(false);
        LOG_DEBUG(L"Cleanup: app stop finished in " +
                  FormatDuration(GetTickCount64() - cleanupStart) +
                  L"; running=" + (g_appRunning.load() ? L"yes" : L"no") + L".");
        const ULONGLONG proxyStopStart = GetTickCount64();
        StopWireGuardProxy();
        LOG_DEBUG(L"Cleanup: wireproxy stop finished in " +
                  FormatDuration(GetTickCount64() - proxyStopStart) +
                  L"; running=" + (g_wireProxyRunning.load() ? L"yes" : L"no") + L".");
        StopByopRelay();
        if (!g_wireProxyConfigPath.empty()) {
            const bool existed = FileExists(g_wireProxyConfigPath);
            DeleteFileW(g_wireProxyConfigPath.c_str());
            LOG_DEBUG(L"Cleanup: generated config " + g_wireProxyConfigPath +
                      L" existed=" + (existed ? L"yes" : L"no") + L", deleted=" +
                      (FileExists(g_wireProxyConfigPath) ? L"no" : L"yes") + L".");
            EmitVerbose(L"> Removed the generated wireproxy config.");
            g_wireProxyConfigPath.clear();
        }
        if (!g_wireProxyExtractedPath.empty()) {
            const bool existed = FileExists(g_wireProxyExtractedPath);
            DeleteFileW(g_wireProxyExtractedPath.c_str());
            LOG_DEBUG(L"Cleanup: extracted binary " + g_wireProxyExtractedPath +
                      L" existed=" + (existed ? L"yes" : L"no") + L", deleted=" +
                      (FileExists(g_wireProxyExtractedPath) ? L"no" : L"yes") + L".");
            EmitVerbose(L"> Removed the extracted wireproxy binary.");
            g_wireProxyExtractedPath.clear();
        }
        if (g_warpManaged.exchange(false)) {
            EmitLog(L"> Disconnecting Cloudflare WARP...");
            DisconnectWarp();
        }
        else {
            EmitVerbose(L"> No managed WARP session to disconnect.");
        }
        if (g_appRunning.load() || g_wireProxyRunning.load() ||
            g_pacListen != INVALID_SOCKET) {
            LOG_ERROR(L"Cleanup left components running: app=" +
                      std::wstring(g_appRunning.load() ? L"yes" : L"no") +
                      L", wireproxy=" + (g_wireProxyRunning.load() ? L"yes" : L"no") +
                      L", pac=" + (g_pacListen != INVALID_SOCKET ? L"listening" : L"stopped") +
                      L".");
        }
        else {
            LOG_DEBUG(L"Cleanup verified: no owned process, listening port or "
                      L"generated file remains.");
        }
        EmitVerbose(L"+ Cleanup complete; closing the activity log.");
        LogFinalSummary(L"launcher closed", 0);
        g_closing.store(true);
        LogShutdown();
        g_main = nullptr;
        g_status = nullptr;
        g_start = nullptr;
        g_changeIp = nullptr;
        g_stop = nullptr;
        g_routeButton = nullptr;
        g_configButton = nullptr;
        g_appButton = nullptr;
        ReleaseBackBuffer();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

