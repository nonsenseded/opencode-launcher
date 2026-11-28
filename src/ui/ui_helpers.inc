// ---------------------------------------------------------------------------
// UI helpers
// ---------------------------------------------------------------------------

static constexpr float kClientW = 920.0f;
static constexpr float kClientH = 660.0f;

static int Scale(int value)
{
    int result = (int)(value * g_scale + 0.5f);
    return result < 1 ? 1 : result;
}

static HFONT MakeFont(int points, int weight, const wchar_t* face)
{
    int dpi = (int)(96.0f * g_scale + 0.5f);
    return CreateFontW(-MulDiv(points, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

static void BuildFonts()
{
    HFONT oldButton = g_buttonFont;
    HFONT oldStatus = g_statusFont;
    HFONT oldTitle = g_titleFont;
    HFONT oldBody = g_bodyFont;
    HFONT oldLabel = g_labelFont;
    HFONT oldLog = g_logFont;
    HFONT oldMark = g_markFont;

    g_buttonFont = MakeFont(10, FW_SEMIBOLD, L"Segoe UI");
    g_statusFont = MakeFont(9, FW_NORMAL, L"Segoe UI");
    g_titleFont = MakeFont(19, FW_SEMIBOLD, L"Segoe UI");
    g_bodyFont = MakeFont(10, FW_NORMAL, L"Segoe UI");
    g_labelFont = MakeFont(8, FW_NORMAL, L"Segoe UI");
    g_logFont = MakeFont(9, FW_NORMAL, L"Consolas");
    g_markFont = MakeFont(15, FW_BOLD, L"Consolas");

    HWND buttons[] = { g_start, g_changeIp, g_stop, g_routeButton,
                       g_configButton, g_appButton };
    for (HWND button : buttons) {
        if (button)
            SendMessageW(button, WM_SETFONT, (WPARAM)g_buttonFont, TRUE);
    }
    if (g_status)
        SendMessageW(g_status, WM_SETFONT, (WPARAM)g_statusFont, TRUE);

    if (oldButton) DeleteObject(oldButton);
    if (oldStatus) DeleteObject(oldStatus);
    if (oldTitle) DeleteObject(oldTitle);
    if (oldBody) DeleteObject(oldBody);
    if (oldLabel) DeleteObject(oldLabel);
    if (oldLog) DeleteObject(oldLog);
    if (oldMark) DeleteObject(oldMark);
}

static void DrawPanelText(HDC dc, const std::wstring& text, RECT rc, HFONT font,
                          COLORREF color, UINT flags)
{
    if (text.empty() || !font || rc.right <= rc.left || rc.bottom <= rc.top)
        return;

    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), (int)text.size(), &rc, flags | DT_NOPREFIX);
    SelectObject(dc, oldFont);
}

static std::wstring RouteLabel()
{
    const int route = g_routeMode.load();
    return route == kRouteNone ? L"Not connected" : RouteName(route);
}

static RECT ComputeLogRect(const RECT& panel);
static void PaintLogView(HDC dc, const RECT& logRect);

// The launcher panel replaces the old embedded console. The activity log is
// painted directly on the card, exactly like the original launcher.
static void PaintPanel(HDC dc, const RECT& panel)
{
    if (panel.right <= panel.left || panel.bottom <= panel.top)
        return;

    RECT card = panel;
    HBRUSH cardBrush = CreateSolidBrush(RGB(19, 19, 19));
    FillRect(dc, &card, cardBrush);
    DeleteObject(cardBrush);
    FrameRect(dc, &card, g_borderBrush);

    int pad = Scale(22);
    if (card.right - card.left < pad * 3 || card.bottom - card.top < pad * 3)
        return;

    int left = card.left + pad;
    int right = card.right - pad;
    int top = card.top + pad;

    RECT mark{ left, top, left + Scale(38), top + Scale(38) };
    HBRUSH markBrush = CreateSolidBrush(RGB(235, 235, 235));
    FillRect(dc, &mark, markBrush);
    DeleteObject(markBrush);
    RECT markText = mark;
    DrawPanelText(dc, L">_", markText, g_markFont, RGB(17, 17, 17),
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT title{ mark.right + Scale(14), top - Scale(3), right, top + Scale(26) };
    DrawPanelText(dc, L"OpenCode Launcher", title, g_titleFont, RGB(238, 238, 238),
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT subtitle{ title.left, title.bottom - Scale(1), right, title.bottom + Scale(17) };
    DrawPanelText(dc, L"Five routes: Cloudflare, WireGuard, BYOP",
                  subtitle, g_labelFont, RGB(148, 148, 148),
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    int lineY = top + Scale(56);
    if (lineY > card.bottom - pad)
        return;

    HPEN pen = CreatePen(PS_SOLID, 1, RGB(42, 42, 42));
    HGDIOBJ oldPen = SelectObject(dc, pen);
    MoveToEx(dc, left, lineY, nullptr);
    LineTo(dc, right, lineY);
    SelectObject(dc, oldPen);
    DeleteObject(pen);

    std::wstring status = g_statusText;
    if (status.empty())
        status = g_appRunning.load() ? L"Running" : L"Ready";
    std::wstring ipText = g_ipText.empty() ? L"Waiting for the tunnel..." : g_ipText;

    std::wstring resolvedPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        if (!g_appPath.empty())
            resolvedPath = g_appPath;
        else
            resolvedPath = g_cliMode.load() ? g_cliPath : g_openCodePath;
    }
    if (!resolvedPath.empty() && !FileExists(resolvedPath))
        resolvedPath.clear();
    std::wstring appText = resolvedPath.empty()
        ? (g_cliMode.load() ? L"Auto-detect (opencode.exe)"
                            : L"Auto-detect (OpenCode.exe)")
        : resolvedPath;

    struct Row {
        const wchar_t* label;
        std::wstring value;
    } rows[] = {
        { L"STATUS", status },
        { L"ROUTE", RouteLabel() },
        { L"PUBLIC IP", ipText },
        { L"APP", appText },
    };

    int y = lineY + Scale(14);
    int rowHeight = Scale(24);
    for (const Row& row : rows) {
        if (y + rowHeight > card.bottom - pad)
            break;
        RECT labelRect{ left, y, left + Scale(96), y + rowHeight };
        DrawPanelText(dc, row.label, labelRect, g_labelFont, RGB(120, 120, 120),
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT valueRect{ left + Scale(104), y, right, y + rowHeight };
        DrawPanelText(dc, row.value, valueRect, g_bodyFont, RGB(226, 226, 226),
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += rowHeight;
    }

    y += Scale(14);
    if (y + Scale(16) > card.bottom - pad)
        return;
    RECT logHeader{ left, y, right, y + Scale(16) };
    DrawPanelText(dc, L"ACTIVITY", logHeader, g_labelFont, RGB(120, 120, 120),
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintLogView(dc, ComputeLogRect(panel));
}

static float FitScaleToWorkArea(float desired, const RECT& work)
{
    float availableW = (float)(work.right - work.left) - 24.0f;
    float availableH = (float)(work.bottom - work.top) - 24.0f;
    if (availableW < 200.0f) availableW = 200.0f;
    if (availableH < 200.0f) availableH = 200.0f;

    float maxScale = std::min(availableW / kClientW, availableH / kClientH);
    if (maxScale < 0.80f)
        maxScale = 0.80f;
    return std::min(desired, maxScale);
}

static float FitScaleToSystem()
{
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    return FitScaleToWorkArea((float)GetDpiForSystem() / 96.0f, work);
}

static float FitScaleToMonitor(float desired, HMONITOR monitor)
{
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info))
        return desired;
    return FitScaleToWorkArea(desired, info.rcWork);
}

static void UpdateRouteButtonText()
{
    if (g_routeButton) {
        std::wstring text = std::wstring(L"Route: ") +
                            RouteName(g_selectedRoute.load());
        SetWindowTextW(g_routeButton, text.c_str());
    }
}

static void UpdateAppButtonText()
{
    if (!g_appButton)
        return;
    SetWindowTextW(g_appButton,
                   g_cliMode.load() ? L"App: CLI" : L"App: Desktop");
}

static void UpdateConfigButtonText()
{
    if (!g_configButton)
        return;

    std::wstring selection;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        selection = g_wireGuardSelection;
    }

    std::wstring label = L"Config: Random";
    if (!selection.empty() && _wcsicmp(selection.c_str(), L"random") != 0)
        label = L"Config: " + selection;
    SetWindowTextW(g_configButton, label.c_str());
}

// The painted activity console occupies the same area the original launcher
// used: from below the ACTIVITY header to the bottom padding of the card.
static RECT ComputeLogRect(const RECT& panel)
{
    int pad = Scale(22);
    int left = panel.left + pad;
    int right = panel.right - pad;
    int top = panel.top + pad;
    int lineY = top + Scale(56);
    int rowsTop = lineY + Scale(14);
    int rowsHeight = Scale(24) * 4;
    int headerTop = rowsTop + rowsHeight + Scale(14);
    int logTop = headerTop + Scale(20);
    int logBottom = panel.bottom - pad;
    if (logBottom < logTop)
        logBottom = logTop;
    return RECT{ left, logTop, right, logBottom };
}

struct LogViewMetrics
{
    RECT view{};
    RECT track{};
    RECT thumb{};
    int lineHeight = 0;
    int visibleLines = 1;
    int totalLines = 0;
    int maxScroll = 0;
    bool scrollable = false;
};

static int ClampInt(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static LogViewMetrics ComputeLogMetrics()
{
    LogViewMetrics m{};
    RECT logRect = ComputeLogRect(g_panelRect);
    m.lineHeight = Scale(18);
    m.view = logRect;

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        m.totalLines = (int)g_logLines.size();
    }

    int height = logRect.bottom - logRect.top;
    m.visibleLines = m.lineHeight > 0 ? height / m.lineHeight : 1;
    if (m.visibleLines < 1)
        m.visibleLines = 1;
    m.maxScroll = m.totalLines > m.visibleLines ? m.totalLines - m.visibleLines : 0;
    m.scrollable = m.maxScroll > 0;
    if (!m.scrollable)
        return m;

    int scrollbarWidth = Scale(10);
    int gap = Scale(6);
    m.view.right = logRect.right - scrollbarWidth - gap;
    if (m.view.right < m.view.left)
        m.view.right = m.view.left;

    m.track = RECT{ logRect.right - scrollbarWidth, logRect.top,
                    logRect.right, logRect.bottom };

    int trackHeight = m.track.bottom - m.track.top;
    int thumbHeight = (int)((long long)trackHeight * m.visibleLines /
                            (m.totalLines > 0 ? m.totalLines : 1));
    int minThumb = Scale(24);
    if (thumbHeight < minThumb)
        thumbHeight = minThumb;
    if (thumbHeight > trackHeight)
        thumbHeight = trackHeight;
    if (thumbHeight < 1)
        thumbHeight = 1;

    int scroll = g_logFollow ? m.maxScroll : ClampInt(g_logScroll, 0, m.maxScroll);
    int maxThumbTop = trackHeight - thumbHeight;
    int thumbTop = m.track.top;
    if (m.maxScroll > 0 && maxThumbTop > 0)
        thumbTop += (int)((long long)maxThumbTop * scroll / m.maxScroll);
    m.thumb = RECT{ m.track.left, thumbTop, m.track.right, thumbTop + thumbHeight };
    return m;
}

static void PaintLogView(HDC dc, const RECT& logRect)
{
    if (logRect.right <= logRect.left || logRect.bottom <= logRect.top)
        return;

    std::vector<std::wstring> lines;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        lines = g_logLines;
    }

    LogViewMetrics m = ComputeLogMetrics();
    int lineHeight = m.lineHeight > 0 ? m.lineHeight : Scale(18);
    int total = (int)lines.size();
    int visible = lineHeight > 0 ? (logRect.bottom - logRect.top) / lineHeight : 1;
    if (visible < 1)
        visible = 1;
    int maxScroll = total > visible ? total - visible : 0;
    int scroll = g_logFollow ? maxScroll : ClampInt(g_logScroll, 0, maxScroll);

    int saved = SaveDC(dc);
    IntersectClipRect(dc, m.view.left, m.view.top, m.view.right, m.view.bottom);
    int y = m.view.top;
    for (int i = scroll; i < total && y < m.view.bottom; ++i) {
        RECT lineRect{ m.view.left, y, m.view.right, y + lineHeight };
        COLORREF color = lines[i].empty() ? RGB(96, 96, 96) : RGB(158, 158, 158);
        DrawPanelText(dc, lines[i], lineRect, g_logFont, color,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += lineHeight;
    }
    RestoreDC(dc, saved);

    if (m.scrollable) {
        HBRUSH trackBrush = CreateSolidBrush(RGB(19, 19, 19));
        FillRect(dc, &m.track, trackBrush);
        DeleteObject(trackBrush);

        COLORREF thumb = g_logScrollDrag ? RGB(150, 150, 150)
                        : g_logScrollHover ? RGB(110, 110, 110)
                                           : RGB(64, 64, 64);
        HBRUSH thumbBrush = CreateSolidBrush(thumb);
        FillRect(dc, &m.thumb, thumbBrush);
        DeleteObject(thumbBrush);
    }
}

static void SetLogScroll(int scroll)
{
    LogViewMetrics m = ComputeLogMetrics();
    g_logScroll = ClampInt(scroll, 0, m.maxScroll);
    g_logFollow = g_logScroll >= m.maxScroll;
    if (g_main)
        InvalidateRect(g_main, &g_panelRect, FALSE);
}

static void ScrollLogBy(int lines)
{
    LogViewMetrics m = ComputeLogMetrics();
    int current = g_logFollow ? m.maxScroll : g_logScroll;
    SetLogScroll(current + lines);
}

static void OnLogAppended()
{
    int total = 0;
    long long emitted = 0;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        total = (int)g_logLines.size();
        emitted = g_logEmitted;
    }

    long long newLines = emitted - g_logLastEmitted;
    if (newLines < 0)
        newLines = 0;
    g_logLastEmitted = emitted;

    // The ring buffer drops old lines once it is full. Shift a scrolled-up view
    // by exactly the number of dropped lines so the user keeps reading the same
    // text instead of jumping, even when several lines arrive in one burst.
    if (!g_logFollow && newLines > 0) {
        long long growth = (long long)total - g_logLastTotal;
        long long dropped = newLines - growth;
        if (dropped > 0) {
            g_logScroll -= (int)dropped;
            if (g_logScroll < 0)
                g_logScroll = 0;
        }
    }
    g_logLastTotal = total;

    if (g_main)
        InvalidateRect(g_main, &g_panelRect, FALSE);
}

static void OnLogWheel(HWND hwnd, WPARAM wParam, LPARAM lParam)
{
    LogViewMetrics m = ComputeLogMetrics();
    if (!m.scrollable)
        return;

    POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
    ScreenToClient(hwnd, &pt);
    if (!PtInRect(&m.view, pt) && !PtInRect(&m.track, pt))
        return;

    int delta = GET_WHEEL_DELTA_WPARAM(wParam);
    int lines = (delta * 3) / WHEEL_DELTA;
    if (lines == 0)
        lines = delta > 0 ? 1 : -1;
    // Wheel up (positive delta) walks back through older lines.
    ScrollLogBy(-lines);
}

static void OnLogMouseDown(HWND hwnd, LPARAM lParam)
{
    LogViewMetrics m = ComputeLogMetrics();
    if (!m.scrollable)
        return;

    POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
    if (!PtInRect(&m.track, pt))
        return;

    if (PtInRect(&m.thumb, pt)) {
        g_logScrollDrag = true;
        g_logDragOffset = pt.y - m.thumb.top;
        SetCapture(hwnd);
    }
    else {
        int page = m.visibleLines > 1 ? m.visibleLines - 1 : 1;
        ScrollLogBy(pt.y < m.thumb.top ? -page : page);
    }
    InvalidateRect(hwnd, &g_panelRect, FALSE);
}

static void OnLogMouseMove(HWND hwnd, LPARAM lParam)
{
    LogViewMetrics m = ComputeLogMetrics();
    if (!m.scrollable) {
        if (g_logScrollHover) {
            g_logScrollHover = false;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return;
    }

    POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };

    if (g_logScrollDrag) {
        int trackHeight = m.track.bottom - m.track.top;
        int thumbHeight = m.thumb.bottom - m.thumb.top;
        int maxThumbTop = trackHeight - thumbHeight;
        if (maxThumbTop < 1)
            return;
        int thumbTop = ClampInt(pt.y - g_logDragOffset, m.track.top,
                                m.track.top + maxThumbTop);
        int scroll = (int)((long long)m.maxScroll *
                           (thumbTop - m.track.top) / maxThumbTop);
        SetLogScroll(scroll);
        return;
    }

    bool hover = PtInRect(&m.track, pt) != FALSE;
    if (hover != g_logScrollHover) {
        g_logScrollHover = hover;
        InvalidateRect(hwnd, &g_panelRect, FALSE);
    }
    if (hover) {
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
    }
}

static void OnLogMouseUp(HWND hwnd)
{
    if (!g_logScrollDrag)
        return;
    g_logScrollDrag = false;
    if (GetCapture() == hwnd)
        ReleaseCapture();
    InvalidateRect(hwnd, &g_panelRect, FALSE);
}

static void LayoutChildren(HWND hwnd)
{
    RECT rc{};
    GetClientRect(hwnd, &rc);

    int margin = Scale(10);
    int barHeight = Scale(32);
    int gap = Scale(8);
    int viewWidth = rc.right - margin * 2;
    int viewHeight = rc.bottom - margin * 2 - barHeight - gap;
    if (viewWidth < 40) viewWidth = 40;
    if (viewHeight < 40) viewHeight = 40;

    g_panelRect = RECT{ margin, margin, margin + viewWidth, margin + viewHeight };

    int x = margin;
    int y = margin + viewHeight + gap;
    int buttonGap = Scale(6);

    struct ButtonSlot {
        HWND handle;
        int width;
    } slots[] = {
        { g_start, Scale(84) },
        { g_changeIp, Scale(96) },
        { g_stop, Scale(84) },
        { g_routeButton, Scale(176) },
        { g_configButton, Scale(170) },
        { g_appButton, Scale(128) },
    };
    for (const ButtonSlot& slot : slots) {
        if (!slot.handle)
            continue;
        // A hidden slot must not leave a gap in the toolbar.
        if ((GetWindowLongPtrW(slot.handle, GWL_STYLE) & WS_VISIBLE) == 0)
            continue;
        MoveWindow(slot.handle, x, y, slot.width, barHeight, TRUE);
        x += slot.width + buttonGap;
    }

    // The status text sits in the remaining right-aligned slot.
    int rightX = x + Scale(4);
    int rightWidth = rc.right - margin - rightX;
    if (rightWidth < Scale(60)) rightWidth = Scale(60);
    if (g_status)
        MoveWindow(g_status, rightX, y, rightWidth, barHeight, TRUE);

    InvalidateRect(hwnd, nullptr, TRUE);
}

static void UpdateUiState(HWND hwnd)
{
    bool busy = g_busy.load();
    bool running = g_appRunning.load();

    // The config picker also stays live while a WireGuard tunnel is up: the
    // desktop app keeps its proxy port, so a new config can be applied to the
    // running tunnel instead of waiting for the next Start.
    const bool configRelevant = !running || RouteIsWireGuard(g_routeMode.load());

    if (g_start) EnableWindow(g_start, !busy && !running);
    if (g_changeIp) EnableWindow(g_changeIp, !busy && running);
    if (g_stop) EnableWindow(g_stop, !busy && running);
    if (g_routeButton) EnableWindow(g_routeButton, !busy && !running);
    if (g_configButton) EnableWindow(g_configButton, !busy && configRelevant);
    if (g_appButton) EnableWindow(g_appButton, !busy && !running);

    HWND buttons[] = { g_start, g_changeIp, g_stop, g_routeButton,
                       g_configButton, g_appButton };
    for (HWND button : buttons) {
        if (button)
            InvalidateRect(button, nullptr, TRUE);
    }

    if (g_status)
        SetWindowTextW(g_status, g_statusText.c_str());

    if (hwnd)
        InvalidateRect(hwnd, &g_panelRect, FALSE);
}

static void StartWorker(HWND hwnd)
{
    bool expected = false;
    if (!g_busy.compare_exchange_strong(expected, true))
        return;

    g_statusText = L"Preparing...";
    UpdateUiState(hwnd);

    std::thread([]() {
        RunPipeline();
        if (g_appRunning.load()) {
            g_lastAddressChangeTick.store(GetTickCount64());
            EmitVerbose(L"> Auto-rotate: next IP change in 10 minutes.");
        }
        g_busy.store(false);
        EmitBusy(false);
        LogEndRun(g_statusText, 0);
    }).detach();
}

static void OnStart(HWND hwnd)
{
    if (g_busy.load() || g_appRunning.load()) {
        EmitVerbose(g_busy.load()
                        ? L"> Start ignored: the launcher is busy."
                        : (g_cliMode.load()
                               ? L"> Start ignored: the OpenCode CLI is already running."
                               : L"> Start ignored: OpenCode Desktop is already running."));
        return;
    }
    if (!g_start)
        return;

    LogBeginRun();
    EmitVerbose(L"> Start requested from the UI.");
    StartWorker(hwnd);
}

// True when Change IP can produce a different public address. WireGuard
// rotates when the config has a rotatable block; the other routes always get
// a fresh identity.
static bool ChangeIpChangesAddress(int route)
{
    if (route == kRouteWireGuardV4 || route == kRouteWireGuardV6) {
        if (WireGuardConfigRotationAvailable())
            return true;
        WireGuardBlock block;
        return FindWireGuardBlock(route == kRouteWireGuardV4, block) &&
               block.rotatable;
    }
    return route != kRouteNone;
}

// Rebuilds the active WireGuard tunnel on the same local ports. The desktop app
// keeps the proxy it was launched with, so only wireproxy is replaced.
static bool RebuildWireGuardTunnel(int route)
{
    std::wstring wgConfig = SelectWireGuardConfigForRun();
    if (!wgConfig.empty()) {
        EmitVerbose(std::wstring(L"> WireGuard config for this reconnect: ") +
                    (WireGuardConfigIsRandom() ? L"random -> " : L"fixed -> ") +
                    BaseName(wgConfig) + L".");
    }

    std::wstring proxy;
    if (!SetupWireGuard(proxy, RouteIsIpv4(route),
                        g_wireProxyPort, g_wireProxyHealthPort))
        return false;

    std::lock_guard<std::mutex> lock(g_routeMutex);
    g_routeProxy = proxy;
    return true;
}

// Change IP re-rolls only the local tunnel/relay on the same local port, so the
// already-running desktop app keeps its proxy setting untouched.
static void ChangeIpNow()
{
    const int route = g_routeMode.load();
    if (route == kRouteNone) {
        EmitLog(L"x No route is connected; press Start first.");
        EmitStatus(L"Press Start first, then use Change IP.");
        EmitBusy(false);
        return;
    }

    const bool wireGuard = RouteIsWireGuard(route);
    const bool changesAddress = ChangeIpChangesAddress(route);
    EmitVerbose(std::wstring(L"> Active route: ") + RouteName(route) +
                L"; address will change: " + (changesAddress ? L"yes" : L"no") +
                L"; local proxy: " + (g_routeProxy.empty() ? std::wstring(L"(unknown)")
                                                           : g_routeProxy) + L".");

    EmitStatus(changesAddress ? L"Changing the IP..."
                              : L"Reconnecting WireGuard...");
    EmitLog(L"");
    EmitLog(changesAddress
                ? L"> Changing IP without restarting the app (" +
                      std::wstring(RouteName(route)) + L")..."
                : L"> Reconnecting WireGuard without restarting the app (" +
                      std::wstring(RouteName(route)) + L")...");

    bool ok = false;
    if (wireGuard) {
        if (changesAddress) {
            if (WireGuardConfigRotationAvailable())
                EmitLog(L"> Switching to another WireGuard config and re-rolling "
                        L"the address on the same local port...");
            else
                EmitLog(L"> Re-rolling the WireGuard address on the same local port...");
        }
        else {
            EmitLog(L"> No rotatable address block is available; reusing the config "
                    L"address on the same local port...");
        }
        ok = RebuildWireGuardTunnel(route);
    }
    else if (RouteIsWarp(route)) {
        EmitLog(L"> Renewing the Cloudflare WARP identity on port 40000...");
        std::wstring warp = EnsureWarp();
        std::wstring warpIp;
        if (!warp.empty() && RenewWarp(warp, warpIp)) {
            {
                std::lock_guard<std::mutex> lock(g_routeMutex);
                g_routeProxy = L"127.0.0.1:40000";
            }
            g_warpManaged.store(true);
            ok = true;
        }
    }
    else if (route == kRouteByop) {
        EmitLog(L"> Swapping the BYOP upstream behind the local relay...");
        ok = ChangeByopUpstream();
    }

    if (!ok) {
        EmitVerbose(L"! The rebuild did not complete; checking whether the previous "
                    L"tunnel is still reachable...");
        // The previous tunnel may still be usable (for example when the new
        // address could not be generated before wireproxy was touched).
        std::wstring stillUp;
        bool reachable = route == kRouteByop
                             ? FetchPublicIpAuto(stillUp)
                             : FetchPublicIpInfo(RouteIsIpv4(route), stillUp);
        if (reachable) {
            EmitIp(stillUp);
            EmitLog(changesAddress
                        ? L"! Change IP did not complete; the previous tunnel is still up (" +
                              stillUp + L")."
                        : L"! Reconnect did not complete; the previous tunnel is still up (" +
                              stillUp + L").");
            EmitStatus(changesAddress
                           ? L"Change IP failed; the previous IP is still active."
                           : L"Reconnect failed; the previous IP is still active.");
        }
        else {
            EmitIp(L"");
            EmitLog(changesAddress
                        ? L"x Change IP failed and the tunnel is down. Press Start to rebuild."
                        : L"x Reconnect failed and the tunnel is down. Press Start to rebuild.");
            EmitStatus(changesAddress ? L"Change IP failed. Press Start to reconnect."
                                      : L"Reconnect failed. Press Start to reconnect.");
        }
        EmitBusy(false);
        return;
    }

    EmitVerbose(L"+ Tunnel/relay rebuilt successfully; refreshing the public IP.");
    std::wstring publicIp;
    bool haveIp = route == kRouteByop ? FetchPublicIpAuto(publicIp, false)
                                      : FetchPublicIpInfo(RouteIsIpv4(route), publicIp);
    if (haveIp) {
        EmitIp(publicIp);
        EmitLog(changesAddress ? L"+ New public IP: " + publicIp
                               : L"+ Public IP: " + publicIp +
                                     L" (config address reused)");
    }
    else {
        EmitIp(L"");
        EmitLog(changesAddress ? L"! The new address could not be read back yet."
                               : L"! The public IP could not be read back yet.");
    }
    EmitStatus(L"Running.");
    EmitBusy(false);
}

// Applies a config picked from the menu to a tunnel that is already up. Only
// wireproxy is rebuilt, on the same local ports, so OpenCode Desktop keeps
// running with the proxy it already has.
static void ApplyWireGuardConfigNow(int route, const std::wstring& previousActive)
{
    // In random mode, exclude the config that was active before the switch so
    // picking "random" while running really rotates instead of reusing it.
    if (WireGuardConfigIsRandom() && !previousActive.empty()) {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        g_wireGuardActiveConfig = previousActive;
    }

    EmitLog(L"");
    EmitLog(L"> Applying WireGuard config: " + WireGuardSelectionLabel() +
            L" (OpenCode stays open)...");
    LOG_DEBUG(std::wstring(L"Config switch: route=") + RouteName(route) +
              L", ports=" + std::to_wstring(g_wireProxyPort) + L"/" +
              std::to_wstring(g_wireProxyHealthPort) + L", previous=" +
              (previousActive.empty() ? std::wstring(L"(none)")
                                      : BaseName(previousActive)) + L".");

    if (!RebuildWireGuardTunnel(route)) {
        EmitIp(L"");
        EmitLog(L"x WireGuard config change failed and the tunnel is down. "
                L"Pick another config, or press Stop and then Start.");
        EmitStatus(L"Config change failed. Press Stop, then Start.");
        return;
    }

    std::wstring publicIp;
    if (FetchPublicIpInfo(RouteIsIpv4(route), publicIp)) {
        EmitIp(publicIp);
        EmitLog(L"+ WireGuard config applied; public IP: " + publicIp);
    }
    else {
        EmitIp(L"");
        EmitLog(L"! WireGuard config applied, but the public IP could not be "
                L"read back yet.");
    }
    EmitStatus(L"Running.");
}

static void RequestChangeIp(HWND hwnd, bool automatic)
{
    if (g_busy.load() || !g_appRunning.load())
        return;

    bool expected = false;
    if (!g_busy.compare_exchange_strong(expected, true))
        return;

    // Restart the 10-minute window after every manual or automatic change.
    g_lastAddressChangeTick.store(GetTickCount64());

    if (automatic)
        EmitLog(L"> Auto-rotate: 10-minute interval elapsed; changing the IP...");
    else
        EmitVerbose(std::wstring(L"> Change IP requested from the UI; route ") +
                    RouteName(g_routeMode.load()) + L".");

    g_statusText = ChangeIpChangesAddress(g_routeMode.load())
                       ? L"Changing the IP..."
                       : L"Reconnecting WireGuard...";
    UpdateUiState(hwnd);

    std::thread([]() {
        ChangeIpNow();
        g_busy.store(false);
        EmitBusy(false);
    }).detach();
}

static void OnChangeIp(HWND hwnd)
{
    RequestChangeIp(hwnd, false);
}

// Called from the 1-second UI timer. The first rotation happens ten minutes
// after the app launched; a manual Change IP also resets the window. Open menus
// are left alone and the check retries on the next tick.
static void MaybeAutoRotate(HWND hwnd)
{
    if (!g_appRunning.load() || g_busy.load() || g_routeMenu || g_configMenu)
        return;
    const ULONGLONG last = g_lastAddressChangeTick.load();
    if (last == 0 || GetTickCount64() - last < kAutoRotateIntervalMs)
        return;
    RequestChangeIp(hwnd, true);
}

static void OnStop(HWND hwnd)
{
    if (g_busy.load() || !g_appRunning.load())
        return;

    EmitVerbose(L"> Stop requested from the UI.");
    const ProcessCleanupResult cleanup = StopDesktopApp(true);

    std::wstring status = g_cliMode.load() ? L"OpenCode CLI stopped"
                                           : L"OpenCode Desktop stopped";
    if (cleanup.survived > 0) {
        status += L"; " + std::to_wstring(cleanup.survived) +
                  L" process(es) still running (see log)";
    }
    else if (cleanup.terminated > 0) {
        status += L"; " + std::to_wstring(cleanup.terminated) +
                  L" process(es) terminated, none left running";
    }
    else {
        status += L"; no child processes were left running";
    }
    status += L".";

    g_statusText = status;
    EmitLog((cleanup.survived > 0 ? L"x " : L"+ ") + status);
    EmitLog(g_cliMode.load()
                ? L"> Press Start to run the OpenCode CLI again."
                : L"> Press Start to run OpenCode Desktop again.");
    UpdateUiState(hwnd);
}

// The route button opens a themed popup with the five selectable routes. It is
// painted by us instead of using a native TrackPopupMenu so it matches the rest
// of the panel. The choice is applied by the next Start (or Change IP for the
// active route).
struct RouteMenuEntry
{
    int route;
    const wchar_t* label;
};

static const RouteMenuEntry kRouteEntries[] = {
    { kRouteWarpV4,      L"Cloudflare IPv4" },
    { kRouteWarpV6,      L"Cloudflare IPv6" },
    { kRouteWireGuardV4, L"WireGuard IPv4" },
    { kRouteWireGuardV6, L"WireGuard IPv6" },
    { kRouteByop,        L"Bring your own proxy" },
};
static const int kRouteEntryCount =
    (int)(sizeof(kRouteEntries) / sizeof(kRouteEntries[0]));

static int RouteMenuPadding()
{
    return Scale(6);
}

static int RouteMenuRowHeight()
{
    return Scale(34);
}

static int RouteMenuWidth()
{
    return Scale(240);
}

static int RouteMenuIndexAt(POINT pt)
{
    int pad = RouteMenuPadding();
    int rowHeight = RouteMenuRowHeight();
    if (pt.x < 0 || pt.x > RouteMenuWidth())
        return -1;
    if (pt.y < pad)
        return -1;
    int index = (pt.y - pad) / rowHeight;
    if (index < 0 || index >= kRouteEntryCount)
        return -1;
    return index;
}

static void CloseRouteMenu();
static void CloseConfigMenu();

static void CommitRouteSelection(HWND hwnd, int route)
{
    if (route == g_selectedRoute.load()) {
        EmitVerbose(L"> Route menu closed; the route is unchanged.");
        return;
    }

    g_selectedRoute.store(route);
    UpdateRouteButtonText();
    LayoutChildren(hwnd);
    SaveSettings();
    EmitLog(L"> Route set to " + std::wstring(RouteName(route)) +
            L" (applied on the next Start).");
    EmitVerbose(L"> Route preference saved to settings.ini.");
    g_statusText = std::wstring(L"Route: ") + RouteName(route) + L".";
    EmitVerbose(L"> Status: " + g_statusText);
    UpdateUiState(hwnd);
}

static void PaintRouteMenu(HWND hwnd, HDC dc)
{
    RECT rc{};
    GetClientRect(hwnd, &rc);

    HBRUSH background = CreateSolidBrush(RGB(22, 22, 22));
    FillRect(dc, &rc, background);
    DeleteObject(background);

    int pad = RouteMenuPadding();
    int rowHeight = RouteMenuRowHeight();
    const int selected = g_selectedRoute.load();

    for (int i = 0; i < kRouteEntryCount; ++i) {
        RECT row{ rc.left, pad + i * rowHeight, rc.right,
                  pad + (i + 1) * rowHeight };
        bool hover = i == g_routeMenuHover;
        bool isSelected = kRouteEntries[i].route == selected;

        if (hover) {
            HBRUSH hoverBrush = CreateSolidBrush(RGB(40, 40, 40));
            FillRect(dc, &row, hoverBrush);
            DeleteObject(hoverBrush);
        }

        if (isSelected) {
            int mid = row.top + rowHeight / 2;
            RECT mark{ row.left + Scale(10), mid - Scale(3),
                       row.left + Scale(16), mid + Scale(3) };
            HBRUSH markBrush = CreateSolidBrush(RGB(190, 190, 190));
            FillRect(dc, &mark, markBrush);
            DeleteObject(markBrush);
        }

        RECT textRect = row;
        textRect.left += Scale(26);
        textRect.right -= Scale(12);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, hover ? RGB(245, 245, 245)
                               : isSelected ? RGB(226, 226, 226)
                                            : RGB(196, 196, 196));
        HGDIOBJ oldFont = SelectObject(dc, g_bodyFont);
        DrawTextW(dc, kRouteEntries[i].label, -1, &textRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                      DT_END_ELLIPSIS);
        SelectObject(dc, oldFont);
    }

    HBRUSH border = CreateSolidBrush(RGB(64, 64, 64));
    FrameRect(dc, &rc, border);
    DeleteObject(border);
}

static LRESULT CALLBACK RouteMenuProc(HWND hwnd, UINT msg, WPARAM wParam,
                                      LPARAM lParam)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        PaintRouteMenu(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int index = RouteMenuIndexAt(pt);
        if (index != g_routeMenuHover) {
            g_routeMenuHover = index;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
        return 0;
    }

    case WM_MOUSELEAVE:
        if (g_routeMenuHover != -1) {
            g_routeMenuHover = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
        if (RouteMenuIndexAt(pt) < 0) {
            CloseRouteMenu();
            return 0;
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int index = RouteMenuIndexAt(pt);
        HWND main = GetParent(hwnd);
        int route = index >= 0 ? kRouteEntries[index].route : kRouteNone;
        CloseRouteMenu();
        if (index >= 0 && main)
            CommitRouteSelection(main, route);
        return 0;
    }

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            CloseRouteMenu();
            return 0;
        }
        if (wParam == VK_RETURN) {
            int index = g_routeMenuHover;
            HWND main = GetParent(hwnd);
            int route = index >= 0 ? kRouteEntries[index].route : kRouteNone;
            CloseRouteMenu();
            if (index >= 0 && main)
                CommitRouteSelection(main, route);
            return 0;
        }
        if (wParam == VK_UP || wParam == VK_DOWN) {
            int index = g_routeMenuHover;
            if (index < 0) {
                index = 0;
            }
            else {
                index += (wParam == VK_DOWN) ? 1 : kRouteEntryCount - 1;
                index %= kRouteEntryCount;
            }
            g_routeMenuHover = index;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_KILLFOCUS:
        CloseRouteMenu();
        return 0;

    case WM_CAPTURECHANGED:
        if (g_routeMenu == hwnd)
            CloseRouteMenu();
        return 0;

    case WM_DESTROY:
        if (g_routeMenu == hwnd)
            g_routeMenu = nullptr;
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void CloseRouteMenu()
{
    HWND menu = g_routeMenu;
    if (!menu)
        return;

    g_routeMenu = nullptr;
    g_routeMenuHover = -1;
    if (GetCapture() == menu)
        ReleaseCapture();
    DestroyWindow(menu);
}

static void ShowRouteMenu(HWND hwnd)
{
    if (g_routeMenu) {
        CloseRouteMenu();
        return;
    }
    if (g_busy.load() || g_appRunning.load())
        return;
    if (!g_routeButton)
        return;

    CloseConfigMenu();

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wc.lpfnWndProc = RouteMenuProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"OpenCodeRouteMenu";
        RegisterClassExW(&wc);
        registered = true;
    }

    int width = RouteMenuWidth();
    int height = RouteMenuPadding() * 2 +
                 RouteMenuRowHeight() * kRouteEntryCount;

    RECT button{};
    GetWindowRect(g_routeButton, &button);
    int x = button.left;
    int y = button.bottom + Scale(4);

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (x + width > work.right)
        x = work.right - width;
    if (x < work.left)
        x = work.left;
    if (y + height > work.bottom)
        y = button.top - height - Scale(4);
    if (y < work.top)
        y = work.top;

    g_routeMenuHover = -1;
    const int selected = g_selectedRoute.load();
    for (int i = 0; i < kRouteEntryCount; ++i) {
        if (kRouteEntries[i].route == selected) {
            g_routeMenuHover = i;
            break;
        }
    }

    EmitVerbose(L"> Route menu opened.");
    g_routeMenu = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"OpenCodeRouteMenu", L"",
        WS_POPUP, x, y, width, height, hwnd, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (!g_routeMenu)
        return;

    ShowWindow(g_routeMenu, SW_SHOW);
    SetForegroundWindow(g_routeMenu);
    SetFocus(g_routeMenu);
    SetCapture(g_routeMenu);
    InvalidateRect(g_routeMenu, nullptr, TRUE);
}

static void OnRouteMenu(HWND hwnd)
{
    ShowRouteMenu(hwnd);
}

static int ConfigMenuRowCount()
{
    // Random + one row per config + Import.
    return (int)g_configMenuItems.size() + 2;
}

static bool ConfigMenuIsImportRow(int index)
{
    return index == (int)g_configMenuItems.size() + 1;
}

static std::wstring ConfigMenuLabel(int index)
{
    if (index == 0)
        return L"Random (one .conf per Start)";
    if (ConfigMenuIsImportRow(index))
        return L"+ Import config...";
    const WireGuardConfigEntry& entry = g_configMenuItems[index - 1];
    return entry.usable ? entry.name : entry.name + L" (template)";
}

static int ConfigMenuMeasureWidth()
{
    if (!g_bodyFont)
        return Scale(280);

    HDC dc = GetDC(nullptr);
    if (!dc)
        return Scale(280);
    HGDIOBJ oldFont = SelectObject(dc, g_bodyFont);
    int maxWidth = 0;
    int maxBlockWidth = 0;
    int total = ConfigMenuRowCount();
    for (int i = 0; i < total; ++i) {
        std::wstring label = ConfigMenuLabel(i);
        SIZE size{};
        if (GetTextExtentPoint32W(dc, label.c_str(), (int)label.size(), &size))
            maxWidth = std::max(maxWidth, (int)size.cx);

        if (i > 0 && !ConfigMenuIsImportRow(i) &&
            i - 1 < (int)g_configMenuBlocks.size() &&
            !g_configMenuBlocks[i - 1].empty()) {
            const std::wstring& block = g_configMenuBlocks[i - 1];
            SIZE blockSize{};
            if (GetTextExtentPoint32W(dc, block.c_str(), (int)block.size(),
                                      &blockSize))
                maxBlockWidth = std::max(maxBlockWidth, (int)blockSize.cx);
        }
    }
    SelectObject(dc, oldFont);
    ReleaseDC(nullptr, dc);

    int width = maxWidth + Scale(52);
    if (maxBlockWidth > 0)
        width = maxWidth + Scale(28) + maxBlockWidth + Scale(52);
    int minWidth = Scale(280);
    int maxWidthLimit = Scale(560);
    if (width < minWidth) width = minWidth;
    if (width > maxWidthLimit) width = maxWidthLimit;
    return width;
}

static int ConfigMenuIndexAt(POINT pt)
{
    int pad = RouteMenuPadding();
    int rowHeight = RouteMenuRowHeight();
    if (pt.x < 0 || pt.x > g_configMenuWidth)
        return -1;
    if (pt.y < pad)
        return -1;
    int row = (pt.y - pad) / rowHeight;
    if (row < 0 || row >= g_configMenuVisibleRows)
        return -1;
    int index = g_configMenuScroll + row;
    int total = ConfigMenuRowCount();
    if (index < 0 || index >= total)
        return -1;
    return index;
}

static bool CommitConfigSelection(HWND hwnd, const std::wstring& selection)
{
    std::wstring previousActive;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        previousActive = g_wireGuardActiveConfig;
        g_wireGuardSelection = selection.empty() ? L"random" : selection;
        g_wireGuardActiveConfig.clear();
    }

    // While a WireGuard tunnel is up, apply the new config immediately instead
    // of waiting for the next Start. The desktop app is not touched.
    const int route = g_routeMode.load();
    bool applyNow = false;
    if (g_appRunning.load() && RouteIsWireGuard(route)) {
        bool expected = false;
        applyNow = g_busy.compare_exchange_strong(expected, true);
    }

    UpdateConfigButtonText();
    UpdateRouteButtonText();
    LayoutChildren(hwnd);
    SaveSettings();

    if (WireGuardConfigIsRandom()) {
        EmitLog(L"> WireGuard config: random (one .conf per Start; Change IP "
                L"picks another when available).");
        g_statusText = L"WireGuard config: random.";
    }
    else {
        EmitLog(L"> WireGuard config: " + selection + L".");
        g_statusText = L"WireGuard config: " + selection + L".";
    }
    EmitVerbose(L"> WireGuard config selection saved to settings.ini.");
    EmitVerbose(L"> Status: " + g_statusText);
    LOG_DEBUG(std::wstring(L"Config menu: selection=") +
              (selection.empty() ? std::wstring(L"(empty)") : selection) +
              L", running=" + (g_appRunning.load() ? L"yes" : L"no") +
              L", route=" + RouteName(route) +
              L", apply_now=" + (applyNow ? L"yes" : L"no") + L".");

    if (applyNow) {
        // Worker thread so the menu closes and the panel stays responsive; the
        // tunnel rebuild itself takes a second or two.
        g_statusText = L"Applying WireGuard config...";
        EmitStatus(g_statusText);
        UpdateUiState(hwnd);
        std::thread([route, previousActive]() {
            ApplyWireGuardConfigNow(route, previousActive);
            g_busy.store(false);
            EmitBusy(false);
        }).detach();
        return true;
    }

    UpdateUiState(hwnd);
    return false;
}

enum class ImportProvider
{
    UnioHost,
    Route64,
    Custom
};

struct ImportConfigDialogState
{
    ImportProvider provider = ImportProvider::UnioHost;
    std::wstring name;
    std::wstring block;
    std::wstring blockSource;
    std::wstring configText;
    bool accepted = false;
};

static const wchar_t* ImportProviderName(ImportProvider provider)
{
    switch (provider) {
    case ImportProvider::UnioHost: return L"UnioHost";
    case ImportProvider::Route64:  return L"Route64";
    default:                       return L"Custom";
    }
}

static const wchar_t* ImportProviderPrefix(ImportProvider provider)
{
    // Every provider uses the same numbered convention: config1.conf,
    // config2.conf, ... The provider only affects block detection.
    (void)provider;
    return L"config";
}

static ImportProvider ImportProviderFromIndex(int index)
{
    switch (index) {
    case 1: return ImportProvider::Route64;
    case 2: return ImportProvider::Custom;
    default: return ImportProvider::UnioHost;
    }
}

static std::wstring NextProviderConfigName(ImportProvider provider)
{
    std::wstring dir = WireGuardConfigDir();
    std::wstring prefix = ImportProviderPrefix(provider);
    for (int i = 1; i < 10000; ++i) {
        std::wstring name = prefix + std::to_wstring(i) + L".conf";
        if (dir.empty() || !FileExists(dir + L"\\" + name))
            return name;
    }
    return prefix + L"1.conf";
}

static std::wstring SanitizeConfigName(const std::wstring& text,
                                       ImportProvider provider)
{
    std::wstring name = TrimSpaces(text);
    name = BaseName(name);
    for (wchar_t& c : name) {
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c) != nullptr)
            c = L'_';
    }
    name = TrimSpaces(name);
    if (name.empty() || name == L"." || name == L"..")
        name = NextProviderConfigName(provider);
    if (!IsConfFileName(name))
        name += L".conf";
    return name;
}

static std::wstring GetDialogText(HWND hwnd, int id)
{
    HWND control = GetDlgItem(hwnd, id);
    if (!control)
        return L"";
    int length = GetWindowTextLengthW(control);
    std::vector<wchar_t> buffer(length + 1, L'\0');
    GetWindowTextW(control, buffer.data(), length + 1);
    return std::wstring(buffer.data());
}

static bool DetectImportedBlock(const std::wstring& raw, bool ipv4,
                                WireGuardBlock& block, std::wstring& source)
{
    WireGuardConfigBlocks parsed = ReadWireGuardConfigBlocks(raw, ipv4);
    if (!parsed.directives.empty()) {
        block = parsed.directives.front();
        source = L"config directive";
        return true;
    }

    WireGuardBlock route;
    if (PickBestRouteBlock(parsed, route)) {
        block = route;
        source = L"PostUp/PostDown";
        return true;
    }

    if (FindProviderBlockInComments(raw, ipv4, block)) {
        source = L"provider comment";
        return true;
    }

    if (FindRotatableBlockAnywhere(raw, ipv4, block)) {
        source = L"config text";
        return true;
    }
    return false;
}

static void UpdateImportHint(HWND hwnd, ImportProvider provider)
{
    const wchar_t* hint = L"";
    switch (provider) {
    case ImportProvider::UnioHost:
        hint = L"UnioHost: the routed block is detected from the config. "
               L"Leave the block empty to auto-detect.";
        break;
    case ImportProvider::Route64:
        hint = L"Route64: paste the dedicated /56 block above, for example "
               L"2001:db8::/32.";
        break;
    default:
        hint = L"Custom: paste the whole config and its routed block. "
               L"Use ... to load a config file.";
        break;
    }
    SetDlgItemTextW(hwnd, IDC_IMPORT_HINT, hint);
}

static void SetImportNameDefault(HWND hwnd, ImportProvider provider)
{
    std::wstring name = NextProviderConfigName(provider);
    SetDlgItemTextW(hwnd, IDC_IMPORT_NAME, name.c_str());
}

static bool DetectBlockForDialog(const std::wstring& configText,
                                 WireGuardBlock& block, std::wstring& source)
{
    const int route = g_selectedRoute.load();
    const bool preferIpv4 = RouteIsWireGuard(route) && RouteIsIpv4(route);
    if (DetectImportedBlock(configText, preferIpv4, block, source))
        return true;
    return DetectImportedBlock(configText, !preferIpv4, block, source);
}

static void LoadConfigFromFileIntoDialog(HWND hwnd,
                                         ImportConfigDialogState* state)
{
    std::vector<wchar_t> file(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"WireGuard config (*.conf)\0*.conf\0"
                      L"All files (*.*)\0*.*\0";
    ofn.lpstrFile = file.data();
    ofn.nMaxFile = (DWORD)file.size();
    ofn.lpstrTitle = L"Load WireGuard config";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) {
        EmitVerbose(L"> Config file load cancelled.");
        return;
    }

    std::wstring path = file.data();
    std::wstring raw;
    if (!ReadTextFile(path, raw)) {
        MessageBoxW(hwnd, L"Could not read the selected config.",
                    L"Import provider config", MB_ICONERROR | MB_OK);
        return;
    }

    SetDlgItemTextW(hwnd, IDC_IMPORT_CONFIG_EDIT, raw.c_str());

    if (state && state->provider == ImportProvider::Custom) {
        std::wstring name = BaseName(path);
        if (!IsConfFileName(name))
            name += L".conf";
        SetDlgItemTextW(hwnd, IDC_IMPORT_NAME, name.c_str());
    }

    WireGuardBlock block;
    std::wstring source;
    if (DetectBlockForDialog(raw, block, source)) {
        SetDlgItemTextW(hwnd, IDC_IMPORT_BLOCK, block.prefix.c_str());
        std::wstring hint = L"Detected " + block.prefix + L" (" + source + L").";
        SetDlgItemTextW(hwnd, IDC_IMPORT_HINT, hint.c_str());
    }

    EmitLog(L"> Loaded WireGuard config from " + path + L".");
}

static void ApplyDarkControlTheme(HWND hwnd);
static void InstallButtonStyle(HWND button);
static void PaintLauncherButton(const DRAWITEMSTRUCT& item, bool primary);

static INT_PTR CALLBACK ImportConfigDlgProc(HWND hwnd, UINT msg,
                                            WPARAM wParam, LPARAM lParam)
{
    auto* state = (ImportConfigDialogState*)GetWindowLongPtrW(
        hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_INITDIALOG: {
        state = (ImportConfigDialogState*)lParam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)state);

        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE,
                                         &dark, sizeof(dark))))
            DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));

        // Native controls need the per-window dark-mode opt-in; without it
        // they fall back to the classic light theme even when the process is
        // in ForceDark mode. The main window's controls are custom-painted, so
        // this dialog is the first place that needs the native path.
        ApplyDarkControlTheme(hwnd);
        for (HWND child = GetWindow(hwnd, GW_CHILD); child;
             child = GetWindow(child, GW_HWNDNEXT)) {
            ApplyDarkControlTheme(child);
            SendMessageW(child, WM_SETFONT, (WPARAM)g_bodyFont, TRUE);
        }

        HWND dialogButtons[] = { GetDlgItem(hwnd, IDOK),
                                 GetDlgItem(hwnd, IDCANCEL),
                                 GetDlgItem(hwnd, IDC_IMPORT_LOAD) };
        for (HWND button : dialogButtons) {
            if (!button)
                continue;
            SendMessageW(button, WM_SETFONT, (WPARAM)g_buttonFont, TRUE);
            InstallButtonStyle(button);
        }
        SendMessageW(hwnd, DM_SETDEFID, IDOK, 0);

        HWND combo = GetDlgItem(hwnd, IDC_IMPORT_PROVIDER);
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"UnioHost");
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"Route64");
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)L"Custom");
        int providerIndex = state ? (int)state->provider : 0;
        SendMessageW(combo, CB_SETCURSEL, providerIndex, 0);

        if (state) {
            if (!state->name.empty())
                SetDlgItemTextW(hwnd, IDC_IMPORT_NAME, state->name.c_str());
            else
                SetImportNameDefault(hwnd, state->provider);
            if (!state->block.empty())
                SetDlgItemTextW(hwnd, IDC_IMPORT_BLOCK, state->block.c_str());
            if (!state->configText.empty())
                SetDlgItemTextW(hwnd, IDC_IMPORT_CONFIG_EDIT,
                                state->configText.c_str());
        }
        else {
            SetImportNameDefault(hwnd, ImportProvider::UnioHost);
        }
        UpdateImportHint(hwnd, state ? state->provider
                                     : ImportProvider::UnioHost);

        RECT owner{};
        RECT dialog{};
        HWND parent = GetParent(hwnd);
        if (parent && GetWindowRect(parent, &owner) &&
            GetWindowRect(hwnd, &dialog)) {
            int width = dialog.right - dialog.left;
            int height = dialog.bottom - dialog.top;
            int x = owner.left + ((owner.right - owner.left) - width) / 2;
            int y = owner.top + ((owner.bottom - owner.top) - height) / 2;
            SetWindowPos(hwnd, nullptr, x, y, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }

        SetFocus(GetDlgItem(hwnd, IDC_IMPORT_CONFIG_EDIT));
        return FALSE;
    }

    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wParam, &rc, g_bgBrush);
        return 1;
    }

    case WM_CTLCOLORDLG:
        return (INT_PTR)g_bgBrush;

    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        HWND control = (HWND)lParam;
        HWND provider = GetDlgItem(hwnd, IDC_IMPORT_PROVIDER);
        if (control && (control == provider ||
                        IsChild(provider, control))) {
            SetTextColor(dc, RGB(235, 235, 235));
            SetBkColor(dc, RGB(15, 15, 15));
            SetBkMode(dc, OPAQUE);
        }
        else {
            SetTextColor(dc, RGB(170, 170, 170));
            SetBkMode(dc, TRANSPARENT);
        }
        return (INT_PTR)g_bgBrush;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, RGB(235, 235, 235));
        SetBkColor(dc, RGB(15, 15, 15));
        return (INT_PTR)g_bgBrush;
    }

    case WM_DRAWITEM: {
        auto* item = (DRAWITEMSTRUCT*)lParam;
        if (!item)
            break;
        if (item->CtlID == IDOK || item->CtlID == IDCANCEL ||
            item->CtlID == IDC_IMPORT_LOAD) {
            PaintLauncherButton(*item, item->CtlID == IDOK);
            return TRUE;
        }
        break;
    }

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_IMPORT_PROVIDER:
            if (HIWORD(wParam) == CBN_SELCHANGE && state) {
                HWND combo = GetDlgItem(hwnd, IDC_IMPORT_PROVIDER);
                int index = (int)SendMessageW(combo, CB_GETCURSEL, 0, 0);
                state->provider = ImportProviderFromIndex(index);
                SetImportNameDefault(hwnd, state->provider);
                UpdateImportHint(hwnd, state->provider);
            }
            return TRUE;

        case IDC_IMPORT_LOAD:
            LoadConfigFromFileIntoDialog(hwnd, state);
            return TRUE;

        case IDOK: {
            if (!state)
                return TRUE;

            std::wstring configText = GetDialogText(hwnd,
                                                    IDC_IMPORT_CONFIG_EDIT);
            if (TrimSpaces(configText).empty()) {
                MessageBoxW(hwnd,
                    L"Paste a WireGuard config first, or use ... to load one "
                    L"from a file.",
                    L"Import provider config",
                    MB_ICONWARNING | MB_OK);
                SetFocus(GetDlgItem(hwnd, IDC_IMPORT_CONFIG_EDIT));
                return TRUE;
            }
            if (configText.find(L"PASTE_") != std::wstring::npos) {
                MessageBoxW(hwnd,
                    L"The config still contains PASTE_ placeholders.\n"
                    L"Fill in your provider details first.",
                    L"Import provider config",
                    MB_ICONWARNING | MB_OK);
                SetFocus(GetDlgItem(hwnd, IDC_IMPORT_CONFIG_EDIT));
                return TRUE;
            }
            if (!ContainsIgnoreCase(configText, L"[Interface]") ||
                !ContainsIgnoreCase(configText, L"PrivateKey")) {
                MessageBoxW(hwnd,
                    L"The pasted text does not look like a WireGuard config.\n"
                    L"It must contain [Interface] and PrivateKey.",
                    L"Import provider config",
                    MB_ICONWARNING | MB_OK);
                SetFocus(GetDlgItem(hwnd, IDC_IMPORT_CONFIG_EDIT));
                return TRUE;
            }

            std::wstring blockText = TrimSpaces(GetDialogText(
                hwnd, IDC_IMPORT_BLOCK));
            WireGuardBlock block;
            bool haveBlock = false;
            std::wstring blockSource;

            if (!blockText.empty()) {
                bool parsed = ParseWireGuardBlock(blockText, false, block);
                if (!parsed)
                    parsed = ParseWireGuardBlock(blockText, true, block);
                if (!parsed) {
                    MessageBoxW(hwnd,
                        L"That is not a valid IPv6 or IPv4 prefix.\n\n"
                        L"Paste the block exactly as the provider gave it, "
                        L"including /56 or /64.",
                        L"Import provider config",
                        MB_ICONWARNING | MB_OK);
                    SetFocus(GetDlgItem(hwnd, IDC_IMPORT_BLOCK));
                    return TRUE;
                }
                haveBlock = true;
                blockSource = L"user-provided";
            }
            else {
                WireGuardBlock detected;
                std::wstring source;
                if (DetectBlockForDialog(configText, detected, source)) {
                    block = detected;
                    haveBlock = true;
                    blockSource = source;
                    SetDlgItemTextW(hwnd, IDC_IMPORT_BLOCK,
                                    block.prefix.c_str());
                }
            }

            if (haveBlock && !block.rotatable) {
                std::wstring warning =
                    L"This block is not wider than a /64 (IPv6) or /32 (IPv4), "
                    L"so the launcher cannot rotate addresses inside it.\n\n"
                    L"Import it anyway?";
                if (MessageBoxW(hwnd, warning.c_str(),
                                L"Import provider config",
                                MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) !=
                    IDYES)
                    return TRUE;
            }

            if (!haveBlock) {
                int answer = MessageBoxW(hwnd,
                    L"No routed block wider than /64 (IPv6) or /32 (IPv4) was "
                    L"found in this config.\n\n"
                    L"Enter the dedicated block in the field above, or choose "
                    L"Yes to import anyway and use the config's own Address "
                    L"entries.\n\n"
                    L"Unique-address rotation will stay off until a block is "
                    L"added.",
                    L"Import provider config",
                    MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
                if (answer != IDYES) {
                    SetFocus(GetDlgItem(hwnd, IDC_IMPORT_BLOCK));
                    return TRUE;
                }
            }

            std::wstring name = SanitizeConfigName(
                GetDialogText(hwnd, IDC_IMPORT_NAME), state->provider);
            std::wstring dir = WireGuardConfigDir();
            std::wstring dest = dir + L"\\" + name;
            if (FileExists(dest)) {
                std::wstring question =
                    L"wireguard\\" + name +
                    L" already exists.\n\nReplace it with the imported config?";
                if (MessageBoxW(hwnd, question.c_str(),
                                L"Import provider config",
                                MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) !=
                    IDYES)
                    return TRUE;
            }

            state->name = name;
            state->block = haveBlock ? block.prefix : L"";
            state->blockSource = blockSource;
            state->configText = configText;
            state->accepted = true;
            EndDialog(hwnd, IDOK);
            return TRUE;
        }

        case IDCANCEL:
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
        break;

    case WM_CLOSE:
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    }

    return FALSE;
}

static bool SameWireGuardBlock(const WireGuardBlock& a,
                               const WireGuardBlock& b)
{
    return a.valid && b.valid && a.ipv4 == b.ipv4 &&
           _wcsicmp(a.prefix.c_str(), b.prefix.c_str()) == 0;
}

static bool ConfigAdvertisesBlockAtRuntime(const std::wstring& raw,
                                           const WireGuardBlock& block)
{
    WireGuardConfigBlocks parsed = ReadWireGuardConfigBlocks(raw, block.ipv4);
    for (const WireGuardBlock& directive : parsed.directives) {
        if (SameWireGuardBlock(directive, block))
            return true;
    }
    WireGuardBlock route;
    return PickBestRouteBlock(parsed, route) && SameWireGuardBlock(route, block);
}

static std::wstring ApplyBlockDirective(const std::wstring& raw,
                                        const WireGuardBlock& block)
{
    std::wstring out;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = raw.find(L'\n', start);
        std::wstring line = raw.substr(
            start, end == std::wstring::npos ? std::wstring::npos
                                             : end - start);
        start = end == std::wstring::npos ? raw.size() + 1 : end + 1;

        WireGuardBlock existing;
        if (ParseWireGuardBlockDirective(TrimSpaces(TrimLine(line)),
                                         block.ipv4, existing))
            continue;

        out += line;
        if (end != std::wstring::npos)
            out += L"\n";
    }
    return L"# opencode-block = " + block.prefix + L"\r\n" + out;
}

static void ImportWireGuardConfig(HWND owner)
{
    ImportConfigDialogState state;
    state.provider = ImportProvider::UnioHost;
    state.name = NextProviderConfigName(state.provider);

    INT_PTR result = DialogBoxParamW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_IMPORT_CONFIG), owner,
        ImportConfigDlgProc, (LPARAM)&state);
    if (result != IDOK || !state.accepted) {
        EmitVerbose(L"> WireGuard config import cancelled.");
        return;
    }

    std::wstring dir = WireGuardConfigDir();
    if (dir.empty()) {
        EmitLog(L"x Import failed: could not resolve the wireguard folder.");
        MessageBoxW(owner, L"Could not resolve the wireguard folder.",
                    L"Import failed", MB_ICONERROR | MB_OK);
        return;
    }
    CreateDirectoryW(dir.c_str(), nullptr);

    WireGuardBlock block;
    bool haveBlock = false;
    if (!state.block.empty()) {
        bool parsed = ParseWireGuardBlock(state.block, false, block);
        if (!parsed)
            parsed = ParseWireGuardBlock(state.block, true, block);
        if (!parsed) {
            EmitLog(L"x Import failed: invalid routed block: " + state.block);
            MessageBoxW(owner, L"The routed block is not a valid prefix.",
                        L"Import failed", MB_ICONERROR | MB_OK);
            return;
        }
        haveBlock = true;
    }

    std::wstring text = state.configText;
    if (haveBlock && !ConfigAdvertisesBlockAtRuntime(text, block)) {
        text = ApplyBlockDirective(text, block);
        EmitLog(L"+ Added the routed block directive to " + state.name + L".");
    }

    std::wstring dest = dir + L"\\" + state.name;
    if (!WriteTextFile(dest, text)) {
        EmitLog(L"x Import failed: could not write " + dest + L".");
        MessageBoxW(owner, L"Could not write the imported config.",
                    L"Import failed", MB_ICONERROR | MB_OK);
        return;
    }

    if (haveBlock) {
        PersistWireGuardBlock(dest, block);
        EmitLog(L"+ Imported " + std::wstring(ImportProviderName(state.provider)) +
                L" config: " + state.name + L" (block " + block.prefix +
                L" from " + state.blockSource + L").");
    }
    else {
        ClearStoredWireGuardBlock(dest);
        EmitLog(L"+ Imported " + std::wstring(ImportProviderName(state.provider)) +
                L" config: " + state.name +
                L" (no routed block; using the config Address as-is).");
    }

    const bool applying = CommitConfigSelection(owner, state.name);
    if (!applying) {
        g_statusText = L"Imported " + state.name +
                       (haveBlock ? L" (" + block.prefix + L")."
                                  : L" (config addresses).");
        UpdateUiState(owner);
    }
}

static void PaintConfigMenu(HWND hwnd, HDC dc)
{
    RECT rc{};
    GetClientRect(hwnd, &rc);

    HBRUSH background = CreateSolidBrush(RGB(22, 22, 22));
    FillRect(dc, &rc, background);
    DeleteObject(background);

    int pad = RouteMenuPadding();
    int rowHeight = RouteMenuRowHeight();

    std::wstring selection;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        selection = g_wireGuardSelection;
    }
    bool random = selection.empty() ||
                  _wcsicmp(selection.c_str(), L"random") == 0;

    int total = ConfigMenuRowCount();
    int last = std::min(total, g_configMenuScroll + g_configMenuVisibleRows);
    for (int index = g_configMenuScroll; index < last; ++index) {
        int rowIndex = index - g_configMenuScroll;
        RECT row{ rc.left, pad + rowIndex * rowHeight, rc.right,
                  pad + (rowIndex + 1) * rowHeight };
        bool hover = index == g_configMenuHover;

        bool selected = false;
        if (index == 0)
            selected = random;
        else if (!ConfigMenuIsImportRow(index))
            selected = !random &&
                       _wcsicmp(g_configMenuItems[index - 1].name.c_str(),
                                selection.c_str()) == 0;

        if (hover) {
            HBRUSH hoverBrush = CreateSolidBrush(RGB(40, 40, 40));
            FillRect(dc, &row, hoverBrush);
            DeleteObject(hoverBrush);
        }

        if (selected) {
            int mid = row.top + rowHeight / 2;
            RECT mark{ row.left + Scale(10), mid - Scale(3),
                       row.left + Scale(16), mid + Scale(3) };
            HBRUSH markBrush = CreateSolidBrush(RGB(190, 190, 190));
            FillRect(dc, &mark, markBrush);
            DeleteObject(markBrush);
        }

        RECT textRect = row;
        textRect.left += Scale(26);
        textRect.right -= Scale(12);

        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ oldFont = SelectObject(dc, g_bodyFont);

        // The routed block sits in a right-aligned column next to the name.
        const std::wstring* block = nullptr;
        if (index > 0 && !ConfigMenuIsImportRow(index) &&
            index - 1 < (int)g_configMenuBlocks.size() &&
            !g_configMenuBlocks[index - 1].empty())
            block = &g_configMenuBlocks[index - 1];
        if (block != nullptr) {
            SIZE blockSize{};
            if (GetTextExtentPoint32W(dc, block->c_str(), (int)block->size(),
                                      &blockSize)) {
                RECT blockRect = textRect;
                blockRect.left = blockRect.right - (int)blockSize.cx;
                if (blockRect.left > textRect.left) {
                    textRect.right = blockRect.left - Scale(20);
                    SetTextColor(dc, hover ? RGB(200, 200, 200)
                                           : RGB(140, 140, 140));
                    DrawTextW(dc, block->c_str(), -1, &blockRect,
                              DT_RIGHT | DT_VCENTER | DT_SINGLELINE |
                                  DT_NOPREFIX);
                }
            }
        }

        SetTextColor(dc, hover ? RGB(245, 245, 245)
                               : selected ? RGB(226, 226, 226)
                                          : RGB(196, 196, 196));
        std::wstring label = ConfigMenuLabel(index);
        DrawTextW(dc, label.c_str(), -1, &textRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                      DT_END_ELLIPSIS);
        SelectObject(dc, oldFont);
    }

    // A slim indicator when the list does not fit.
    if (total > g_configMenuVisibleRows) {
        int trackHeight = rc.bottom - rc.top - pad * 2;
        int thumbHeight = std::max(Scale(18),
            trackHeight * g_configMenuVisibleRows / total);
        int maxScroll = total - g_configMenuVisibleRows;
        int thumbTop = pad;
        if (maxScroll > 0)
            thumbTop += (trackHeight - thumbHeight) * g_configMenuScroll / maxScroll;
        RECT track{ rc.right - Scale(5), pad, rc.right - Scale(2),
                    rc.bottom - pad };
        RECT thumb{ track.left, thumbTop, track.right, thumbTop + thumbHeight };
        HBRUSH trackBrush = CreateSolidBrush(RGB(19, 19, 19));
        FillRect(dc, &track, trackBrush);
        DeleteObject(trackBrush);
        HBRUSH thumbBrush = CreateSolidBrush(RGB(90, 90, 90));
        FillRect(dc, &thumb, thumbBrush);
        DeleteObject(thumbBrush);
    }

    HBRUSH border = CreateSolidBrush(RGB(64, 64, 64));
    FrameRect(dc, &rc, border);
    DeleteObject(border);
}

static LRESULT CALLBACK ConfigMenuProc(HWND hwnd, UINT msg, WPARAM wParam,
                                       LPARAM lParam)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        PaintConfigMenu(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int index = ConfigMenuIndexAt(pt);
        if (index != g_configMenuHover) {
            g_configMenuHover = index;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{};
        track.cbSize = sizeof(track);
        track.dwFlags = TME_LEAVE;
        track.hwndTrack = hwnd;
        TrackMouseEvent(&track);
        return 0;
    }

    case WM_MOUSELEAVE:
        if (g_configMenuHover != -1) {
            g_configMenuHover = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_MOUSEWHEEL: {
        int total = ConfigMenuRowCount();
        int maxScroll = std::max(0, total - g_configMenuVisibleRows);
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        int lines = delta / WHEEL_DELTA;
        if (lines == 0)
            lines = delta > 0 ? 1 : -1;
        int scroll = g_configMenuScroll - lines;
        if (scroll < 0) scroll = 0;
        if (scroll > maxScroll) scroll = maxScroll;
        if (scroll != g_configMenuScroll) {
            g_configMenuScroll = scroll;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
        if (ConfigMenuIndexAt(pt) < 0) {
            CloseConfigMenu();
            return 0;
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        POINT pt{ (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int index = ConfigMenuIndexAt(pt);
        if (index < 0)
            return 0;
        HWND main = GetParent(hwnd);
        if (ConfigMenuIsImportRow(index)) {
            CloseConfigMenu();
            if (main)
                ImportWireGuardConfig(main);
            return 0;
        }
        std::wstring selection;
        if (index == 0)
            selection = L"random";
        else if (index > 0)
            selection = g_configMenuItems[index - 1].name;
        CloseConfigMenu();
        if (!selection.empty() && main)
            CommitConfigSelection(main, selection);
        return 0;
    }

    case WM_KEYDOWN: {
        int total = ConfigMenuRowCount();
        if (wParam == VK_ESCAPE) {
            CloseConfigMenu();
            return 0;
        }
        if (wParam == VK_RETURN) {
            int index = g_configMenuHover;
            HWND main = GetParent(hwnd);
            if (ConfigMenuIsImportRow(index)) {
                CloseConfigMenu();
                if (main)
                    ImportWireGuardConfig(main);
                return 0;
            }
            std::wstring selection;
            if (index == 0)
                selection = L"random";
            else if (index > 0 && index < total)
                selection = g_configMenuItems[index - 1].name;
            CloseConfigMenu();
            if (!selection.empty() && main)
                CommitConfigSelection(main, selection);
            return 0;
        }
        if (wParam == VK_UP || wParam == VK_DOWN) {
            int index = g_configMenuHover;
            if (index < 0)
                index = 0;
            else
                index = (index + (wParam == VK_DOWN ? 1 : total - 1)) % total;
            g_configMenuHover = index;
            if (index < g_configMenuScroll)
                g_configMenuScroll = index;
            else if (index >= g_configMenuScroll + g_configMenuVisibleRows)
                g_configMenuScroll = index - g_configMenuVisibleRows + 1;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;
    }

    case WM_KILLFOCUS:
        CloseConfigMenu();
        return 0;

    case WM_CAPTURECHANGED:
        if (g_configMenu == hwnd)
            CloseConfigMenu();
        return 0;

    case WM_DESTROY:
        if (g_configMenu == hwnd)
            g_configMenu = nullptr;
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void CloseConfigMenu()
{
    HWND menu = g_configMenu;
    if (!menu)
        return;

    g_configMenu = nullptr;
    g_configMenuHover = -1;
    g_configMenuScroll = 0;
    g_configMenuVisibleRows = 0;
    g_configMenuWidth = 0;
    g_configMenuItems.clear();
    g_configMenuBlocks.clear();
    if (GetCapture() == menu)
        ReleaseCapture();
    DestroyWindow(menu);
}

static void ShowConfigMenu(HWND hwnd)
{
    if (g_configMenu) {
        CloseConfigMenu();
        return;
    }
    if (g_busy.load())
        return;
    // While OpenCode Desktop is running the picker stays available on a
    // WireGuard tunnel: a commit rebuilds wireproxy on the same local port.
    if (g_appRunning.load() && !RouteIsWireGuard(g_routeMode.load()))
        return;
    if (!g_configButton)
        return;

    CloseRouteMenu();

    g_configMenuItems = ListWireGuardConfigs();
    if (g_configMenuItems.empty()) {
        // Keep the menu usable so the Import row is reachable even before the
        // first config exists.
        EmitVerbose(L"> No WireGuard configs found; the menu still offers Import.");
    }

    // Resolve each config's routed block once so the menu can show it beside
    // the name. Only WireGuard routes use these prefixes.
    g_configMenuBlocks.assign(g_configMenuItems.size(), std::wstring());
    const int menuRoute = g_selectedRoute.load();
    if (RouteIsWireGuard(menuRoute)) {
        const bool menuIpv4 = RouteIsIpv4(menuRoute);
        for (size_t i = 0; i < g_configMenuItems.size(); ++i) {
            WireGuardBlock block;
            if (FindWireGuardBlockForConfig(g_configMenuItems[i].path, menuIpv4,
                                            block) &&
                block.valid && !block.prefix.empty()) {
                g_configMenuBlocks[i] = block.prefix;
            }
        }
    }

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wc.lpfnWndProc = ConfigMenuProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"OpenCodeConfigMenu";
        RegisterClassExW(&wc);
        registered = true;
    }

    int total = ConfigMenuRowCount();
    int rowHeight = RouteMenuRowHeight();
    int pad = RouteMenuPadding();
    g_configMenuWidth = ConfigMenuMeasureWidth();

    RECT button{};
    GetWindowRect(g_configButton, &button);
    int x = button.left;
    int y = button.bottom + Scale(4);

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    int below = work.bottom - y - Scale(4);
    int above = button.top - work.top - Scale(8);
    int available = std::max(below, above);
    int visible = (available - pad * 2) / rowHeight;
    if (visible < 1) visible = 1;
    if (visible > total) visible = total;
    g_configMenuVisibleRows = visible;

    int height = pad * 2 + visible * rowHeight;
    if (y + height > work.bottom) {
        y = button.top - height - Scale(4);
        if (y < work.top)
            y = work.top;
    }
    if (x + g_configMenuWidth > work.right)
        x = work.right - g_configMenuWidth;
    if (x < work.left)
        x = work.left;

    std::wstring selection;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        selection = g_wireGuardSelection;
    }
    bool random = selection.empty() ||
                  _wcsicmp(selection.c_str(), L"random") == 0;
    int selected = 0;
    if (!random) {
        for (int i = 0; i < (int)g_configMenuItems.size(); ++i) {
            if (_wcsicmp(g_configMenuItems[i].name.c_str(),
                         selection.c_str()) == 0) {
                selected = i + 1;
                break;
            }
        }
    }

    g_configMenuHover = selected;
    g_configMenuScroll = 0;
    if (selected >= g_configMenuVisibleRows)
        g_configMenuScroll = selected - g_configMenuVisibleRows + 1;

    EmitVerbose(L"> WireGuard config menu opened (" +
                std::to_wstring(g_configMenuItems.size()) + L" config(s)).");
    g_configMenu = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"OpenCodeConfigMenu", L"",
        WS_POPUP, x, y, g_configMenuWidth, height, hwnd, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (!g_configMenu)
        return;

    ShowWindow(g_configMenu, SW_SHOW);
    SetForegroundWindow(g_configMenu);
    SetFocus(g_configMenu);
    SetCapture(g_configMenu);
    InvalidateRect(g_configMenu, nullptr, TRUE);
}

static void OnConfigMenu(HWND hwnd)
{
    ShowConfigMenu(hwnd);
}

static void OnToggleAppMode(HWND hwnd)
{
    if (g_busy.load() || g_appRunning.load())
        return;

    g_cliMode.store(!g_cliMode.load());

    // Refresh the panel path for the newly selected mode.
    std::wstring detected = g_cliMode.load() ? DetectOpenCodeCli()
                                             : DetectOpenCodeDesktop();
    if (!detected.empty()) {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        if (g_cliMode.load())
            g_cliPath = detected;
        else
            g_openCodePath = detected;
    }

    UpdateAppButtonText();
    SaveSettings();

    EmitLog(g_cliMode.load()
        ? L"> App mode: OpenCode CLI (terminal)."
        : L"> App mode: OpenCode Desktop.");
    g_statusText = g_cliMode.load()
        ? L"App: OpenCode CLI selected. Press Start to launch it."
        : L"App: OpenCode Desktop selected. Press Start to launch it.";
    EmitVerbose(L"> Status: " + g_statusText);
    UpdateUiState(hwnd);
}

static HICON MakeAppIcon()
{
    const int size = 32;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, size, size);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    HGDIOBJ oldBitmap = SelectObject(mem, color);

    RECT rect{ 0, 0, size, size };
    HBRUSH background = CreateSolidBrush(RGB(22, 22, 22));
    FillRect(mem, &rect, background);
    DeleteObject(background);

    HPEN pen = CreatePen(PS_SOLID, 2, RGB(226, 226, 226));
    HGDIOBJ oldPen = SelectObject(mem, pen);
    MoveToEx(mem, 9, 9, nullptr);
    LineTo(mem, 17, 16);
    LineTo(mem, 9, 23);
    MoveToEx(mem, 20, 23, nullptr);
    LineTo(mem, 25, 23);
    SelectObject(mem, oldPen);
    DeleteObject(pen);

    SelectObject(mem, oldBitmap);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);

    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = color;
    info.hbmMask = mask;
    HICON icon = CreateIconIndirect(&info);

    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

