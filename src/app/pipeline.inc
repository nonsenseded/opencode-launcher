// ---------------------------------------------------------------------------
// Pipeline
// ---------------------------------------------------------------------------

// A launch that never produces an app leaves nothing for Change IP or Stop to
// manage, so the tunnel is torn down immediately instead of idling. The status
// set by the caller (for example "Launch failed: ... not found.") is kept.
static void AbortPipelineAfterAppFailure()
{
    EmitLog(L"> No app was launched; tearing the tunnel down...");
    StopWireGuardProxy();
    StopByopRelay();
    if (g_warpManaged.exchange(false)) {
        EmitLog(L"> Disconnecting the Cloudflare WARP session...");
        DisconnectWarp();
    }
    g_routeMode.store(kRouteNone);
    EmitIp(L"");
    EmitVerbose(L"+ Tunnel torn down after the launch was cancelled.");
    EmitBusy(false);
}

// Defined with the other settings helpers below. RunPipeline persists the mode
// that actually launched, so reopening the launcher restores that choice even
// when the user did not touch the mode button.
static void SaveSettings();

static void RunPipeline()
{
    LOG_MODULE(L"pipeline");
    LOG_OP(L"RunPipeline");
    EmitBusy(true);
    EmitStatus(L"Preparing...");
    EmitIp(L"");
    EmitLog(L"");
    EmitLog(L"----------------------------");
    EmitLog(L"> OpenCode Launcher - preparing the launcher...");
    EmitLog(L"> Selected route: " + std::wstring(RouteName(g_selectedRoute.load())));
    EmitLog(L"> App mode: " +
            std::wstring(g_cliMode.load() ? L"OpenCode CLI (terminal)"
                                          : L"OpenCode Desktop"));
    EmitVerbose(L"> Requested family: " +
                std::wstring(RouteIsIpv4(g_selectedRoute.load()) ? L"IPv4" : L"IPv6") +
                L"; unique address: always on; verbose log: " +
                (g_verbose ? L"on" : L"off") + L".");

    // Check before touching the network: an app that is already running cannot
    // be retro-proxied, so there is no point bringing a tunnel up for it.
    if (!g_cliMode.load()) {
        std::wstring installedDesktop = DetectOpenCodeDesktop();
        EmitVerbose(installedDesktop.empty()
                        ? L"> Desktop app scan: not found yet."
                        : L"> Desktop app scan: " + installedDesktop);
        DWORD earlyPid = 0;
        if (FindRunningDesktopApp(installedDesktop, &earlyPid)) {
            EmitLog(L"x OpenCode Desktop is already running (PID " +
                    std::to_wstring(earlyPid) + L").");
            EmitLog(L"  Close it first: an app that is already running cannot be proxied.");
            EmitStatus(L"Close OpenCode Desktop, then press Start again.");
            EmitBusy(false);
            return;
        }
        EmitVerbose(L"+ No other desktop instance is running.");
    }
    else {
        std::wstring installedCli = DetectOpenCodeCli();
        EmitVerbose(installedCli.empty()
                        ? L"> CLI scan: not found yet."
                        : L"> CLI scan: " + installedCli);
    }

    const int selected = g_selectedRoute.load();
    const bool ipv4 = RouteIsIpv4(selected);
    bool connected = false;
    std::wstring proxy;

    // One transport per session: tear down leftovers from a previous
    // Start/Stop cycle before bringing up the selected route.
    EmitVerbose(L"> Clearing any transport left from a previous session...");
    StopWireGuardProxy();
    StopByopRelay();
    if (g_warpManaged.exchange(false)) {
        EmitLog(L"> Disconnecting the previous Cloudflare WARP session...");
        DisconnectWarp();
    }
    g_routeMode.store(kRouteNone);
    EmitVerbose(L"+ Previous session transports are clear.");
    LogPhaseMark(L"prepare");

    if (RouteIsWireGuard(selected)) {
        EmitVerbose(L"> WireGuard selected; starting the userspace tunnel first.");
        std::wstring wgConfig = SelectWireGuardConfigForRun();
        if (!wgConfig.empty()) {
            EmitVerbose(std::wstring(L"> WireGuard config mode: ") +
                        (WireGuardConfigIsRandom() ? L"random" : L"fixed") +
                        L"; picked " + BaseName(wgConfig) + L".");
        }
        EmitStatus(L"Setting up the userspace WireGuard proxy...");
        if (SetupWireGuard(proxy, ipv4)) {
            g_routeMode.store(selected);
            connected = true;
            EmitStatus(std::wstring(L"Connected through ") + RouteName(selected) + L".");
            if (g_warpManaged.exchange(false)) {
                EmitLog(L"> Disconnecting the Cloudflare WARP fallback...");
                DisconnectWarp();
            }
        }
        else {
            EmitLog(L"! WireGuard is unavailable; falling back to Cloudflare WARP.");
        }
    }

    // Cloudflare is used when explicitly selected, or as the WireGuard fallback.
    if (!connected && (RouteIsWireGuard(selected) || RouteIsWarp(selected))) {
        const int warpRoute = ipv4 ? kRouteWarpV4 : kRouteWarpV6;
        EmitVerbose(std::wstring(L"> Using Cloudflare WARP (") +
                    (RouteIsWarp(selected) ? L"selected route" : L"WireGuard fallback") +
                    L") on 127.0.0.1:40000.");
        EmitStatus(L"Setting up Cloudflare WARP...");

        std::wstring warp = EnsureWarp();
        if (warp.empty()) {
            EmitStatus(L"Setup stopped: Cloudflare WARP is unavailable.");
            EmitLog(L"x Setup stopped: Cloudflare WARP is unavailable.");
            EmitBusy(false);
            return;
        }

        EmitStatus(L"Renewing WARP and verifying the tunnel...");
        std::wstring warpIp;
        if (!RenewWarp(warp, warpIp)) {
            EmitStatus(L"Setup stopped: WARP is not routing traffic.");
            EmitLog(L"x Setup stopped: WARP is not routing traffic.");
            EmitLog(L"  OpenCode was not launched, so your real IP is not exposed.");
            EmitBusy(false);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(g_routeMutex);
            g_routeProxy = L"127.0.0.1:40000";
        }
        g_warpManaged.store(true);
        g_routeMode.store(warpRoute);
        connected = true;
        EmitStatus(std::wstring(L"Connected through ") + RouteName(warpRoute) + L".");
    }

    if (!connected && selected == kRouteByop) {
        EmitVerbose(L"> BYOP selected; building the local relay.");
        EmitStatus(L"Setting up the bring-your-own-proxy relay...");
        if (!SetupByop(proxy)) {
            EmitStatus(L"Setup stopped: no working upstream proxy was found.");
            EmitLog(L"x Setup stopped: no working upstream proxy was found.");
            EmitLog(L"  Set [byop] proxy= in settings.ini or try again later.");
            EmitBusy(false);
            return;
        }
        g_routeMode.store(kRouteByop);
        connected = true;
        EmitStatus(L"Connected through the bring-your-own-proxy relay.");
    }

    if (!connected) {
        EmitStatus(L"Setup stopped: no route could be established.");
        EmitLog(L"x Setup stopped: no route could be established.");
        EmitBusy(false);
        return;
    }

    const int active = g_routeMode.load();
    LogPhaseMark(L"spawn");
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        if (!g_routeProxy.empty())
            EmitLog(L"+ Local proxy for the app: http://" + g_routeProxy +
                    L" (kept for the whole session, so Change IP never restarts it)");
    }
    std::wstring publicIp;
    EmitVerbose(std::wstring(L"> Reading the public IP through ") +
                (active == kRouteByop ? L"the BYOP relay" : L"the active tunnel") + L"...");
    bool haveIp = active == kRouteByop ? FetchPublicIpAuto(publicIp, false)
                                       : FetchPublicIpInfo(RouteIsIpv4(active), publicIp);
    if (haveIp) {
        EmitIp(publicIp);
        EmitLog(L"+ Public IP: " + publicIp);
    }
    else {
        EmitLog(L"! Could not read the public IP address.");
    }
    EmitStatus(L"");

    if (g_cliMode.load()) {
        EmitVerbose(L"> Locating the OpenCode CLI...");
        std::wstring cli = EnsureOpenCodeCli();
        if (cli.empty()) {
            AbortPipelineAfterAppFailure();
            return;
        }
        EmitVerbose(L"+ CLI executable: " + cli);

        EmitLog(L"> Launching OpenCode CLI...");
        if (LaunchCliApp(cli)) {
            LogPhaseMark(L"run");
            EmitStatus(L"Running.");
            // Remember the mode that really launched, not just the last toggle.
            SaveSettings();
            EmitVerbose(L"+ Launcher pipeline finished.");
        }
        else {
            EmitStatus(L"OpenCode CLI could not be launched.");
            EmitLog(L"x Launcher pipeline stopped because the CLI did not start.");
            AbortPipelineAfterAppFailure();
            return;
        }
        EmitBusy(false);
        return;
    }

    EmitVerbose(L"> Locating the desktop executable...");
    std::wstring oc = EnsureOpenCode();
    if (oc.empty()) {
        AbortPipelineAfterAppFailure();
        return;
    }
    EmitVerbose(L"+ Desktop executable: " + oc);

    DWORD otherPid = 0;
    if (FindRunningDesktopApp(oc, &otherPid)) {
        EmitLog(L"x OpenCode Desktop is already running (PID " +
                std::to_wstring(otherPid) + L").");
        EmitLog(L"  Close it first: an app that is already running cannot be proxied.");
        EmitStatus(L"Close OpenCode Desktop, then press Start again.");
        EmitBusy(false);
        return;
    }
    EmitVerbose(L"+ Desktop executable is not running yet.");

    EmitLog(L"> Launching OpenCode Desktop...");
    if (LaunchDesktopApp(oc)) {
        LogPhaseMark(L"run");
        EmitStatus(L"Running.");
        // Remember the mode that really launched, not just the last toggle.
        SaveSettings();
        EmitVerbose(L"+ Launcher pipeline finished.");
    }
    else {
        EmitStatus(L"OpenCode Desktop could not be launched.");
        EmitLog(L"x Launcher pipeline stopped because the desktop did not start.");
        AbortPipelineAfterAppFailure();
        return;
    }
    EmitBusy(false);
}

