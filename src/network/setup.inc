// ---------------------------------------------------------------------------
// Setup steps
// ---------------------------------------------------------------------------

// Runs winget hidden and logs its output. The caller re-detects the app after
// this returns, so the exit code is only a hint; the executable check is the
// real verdict.
static bool InstallPackageWithWinget(const wchar_t* packageId,
                                     const std::wstring& displayName,
                                     bool silent)
{
    std::wstring winget = FindOnPath(L"winget.exe");
    if (winget.empty()) {
        EmitLog(L"! winget was not found on this PC.");
        return false;
    }

    std::wstring command = L"\"" + winget + L"\" install --id " + packageId +
        L" -e --source winget --accept-package-agreements "
        L"--accept-source-agreements --disable-interactivity";
    if (silent)
        command += L" --silent";

    EmitLog(L"> Installing " + displayName + L" with winget...");
    DWORD code = (DWORD)-1;
    std::wstring output;
    if (!RunCommand(command, &code, &output, 900000)) {
        EmitLog(L"x Could not start winget.");
        return false;
    }
    EmitCommandOutput(output);
    if (code != 0) {
        EmitLog(L"x winget exited with code " + std::to_wstring(code) + L".");
        return false;
    }
    EmitLog(L"+ " + displayName + L" installed with winget.");
    return true;
}

static bool AskAutomaticInstall(const std::wstring& appName,
                                const std::wstring& manualHint)
{
    if (!g_main)
        return false;

    std::wstring message =
        appName + L" was not found on this PC.\n\n"
        L"Yes: download and install it automatically now.\n"
        L"No: cancel this launch so you can install it manually.\n\n" +
        manualHint;
    return MessageBoxW(g_main, message.c_str(), L"OpenCode Launcher",
                       MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON1 |
                       MB_SETFOREGROUND) == IDYES;
}

static std::wstring EnsureOpenCode()
{
    EmitLog(L"> Looking for the OpenCode desktop app...");

    std::wstring oc = DetectOpenCodeDesktop();
    if (!oc.empty()) {
        {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            g_openCodePath = oc;
        }
        EmitLog(L"+ OpenCode Desktop found.");
        EmitLog(L"  " + oc);
        return oc;
    }

    EmitLog(L"x OpenCode Desktop is not installed.");
    if (!AskAutomaticInstall(
            L"OpenCode Desktop",
            L"Manual download: https://opencode.ai/download")) {
        EmitLog(L"x Launch failed: no OpenCode Desktop executable found.");
        EmitLog(L"  Install it manually from https://opencode.ai/download, "
                L"then press Start again.");
        EmitStatus(L"Launch failed: OpenCode Desktop not found.");
        return L"";
    }

    EmitStatus(L"Installing OpenCode Desktop...");
    if (!InstallPackageWithWinget(L"Anomaly.OpenCode.Desktop",
                                  L"OpenCode Desktop", true)) {
        EmitLog(L"x Automatic OpenCode Desktop installation failed.");
        EmitLog(L"  Install it manually from https://opencode.ai/download, "
                L"then press Start again.");
        EmitStatus(L"Launch failed: OpenCode Desktop could not be installed.");
        return L"";
    }

    Sleep(1000);
    oc = DetectOpenCodeDesktop();
    if (oc.empty()) {
        EmitLog(L"x OpenCode Desktop is still not available after the install.");
        EmitLog(L"x Launch failed: no OpenCode Desktop executable found.");
        EmitStatus(L"Launch failed: OpenCode Desktop not found.");
        return L"";
    }

    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        g_openCodePath = oc;
    }
    EmitLog(L"+ OpenCode Desktop installed.");
    EmitLog(L"  " + oc);
    return oc;
}

static std::wstring EnsureOpenCodeCli()
{
    EmitLog(L"> Looking for the OpenCode CLI...");

    std::wstring cli = DetectOpenCodeCli();
    if (!cli.empty()) {
        {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            g_cliPath = cli;
        }
        EmitLog(L"+ OpenCode CLI found.");
        EmitLog(L"  " + cli);
        return cli;
    }

    EmitLog(L"x OpenCode CLI is not installed.");
    if (!AskAutomaticInstall(
            L"OpenCode CLI",
            L"Manual install: npm i -g @opencode/cli\n"
            L"Download page: https://opencode.ai/download")) {
        EmitLog(L"x Launch failed: no OpenCode CLI executable found.");
        EmitLog(L"  Install it manually with: npm i -g @opencode/cli");
        EmitStatus(L"Launch failed: OpenCode CLI not found.");
        return L"";
    }

    EmitStatus(L"Installing OpenCode CLI...");
    bool installed = InstallPackageWithWinget(L"Anomaly.OpenCode",
                                              L"OpenCode CLI", false);

    // A machine that already has Node can still get the CLI through npm when
    // winget is missing or fails.
    if (!installed) {
        std::wstring npm = DetectNpm();
        if (npm.empty()) {
            EmitLog(L"! npm was not found either.");
        }
        else {
            EmitLog(L"! Trying npm instead...");
            std::wstring command = L"cmd.exe /d /s /c \"\"" + npm +
                L"\" install -g @opencode/cli@latest\"";
            EmitLog(L"> Installing OpenCode CLI with npm...");
            DWORD code = (DWORD)-1;
            std::wstring output;
            if (RunCommand(command, &code, &output, 900000)) {
                EmitCommandOutput(output);
                installed = (code == 0);
                if (!installed)
                    EmitLog(L"x npm exited with code " +
                            std::to_wstring(code) + L".");
            }
            else {
                EmitLog(L"x Could not start npm.");
            }
        }
    }

    if (!installed) {
        EmitLog(L"  Install it manually with: npm i -g @opencode/cli");
        EmitStatus(L"Launch failed: OpenCode CLI could not be installed.");
        return L"";
    }

    Sleep(1000);
    cli = DetectOpenCodeCli();
    if (cli.empty()) {
        EmitLog(L"x OpenCode CLI is still not available after the install.");
        EmitLog(L"x Launch failed: no OpenCode CLI executable found.");
        EmitStatus(L"Launch failed: OpenCode CLI not found.");
        return L"";
    }

    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        g_cliPath = cli;
    }
    EmitLog(L"+ OpenCode CLI installed.");
    EmitLog(L"  " + cli);
    return cli;
}

static std::wstring EnsureWarp()
{
    EmitLog(L"> Checking Cloudflare WARP...");

    std::wstring warp = DetectWarp();
    if (!warp.empty()) {
        EmitLog(L"+ Cloudflare WARP found.");
        EmitLog(L"  " + warp);
        return warp;
    }

    EmitLog(L"! Cloudflare WARP is missing. Downloading the installer...");
    std::wstring temp = GetEnv(L"TEMP");
    std::wstring msi = (temp.empty() ? GetEnv(L"LOCALAPPDATA") : temp) + L"\\Cloudflare_WARP.msi";
    DeleteFileW(msi.c_str());

    bool downloaded = WinHttpDownload(L"https://downloads.cloudflareclient.com/v1/download/windows/ga", msi);

    LARGE_INTEGER fileSize{};
    HANDLE file = CreateFileW(msi.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        GetFileSizeEx(file, &fileSize);
        CloseHandle(file);
    }

    if (!downloaded || fileSize.QuadPart < 5000000) {
        EmitLog(L"x Could not download a valid WARP installer.");
        EmitLog(L"  Install manually: https://1.1.1.1/");
        DeleteFileW(msi.c_str());
        return L"";
    }

    EmitLog(L"+ Installer downloaded (" + FormatMegabytes((ULONGLONG)fileSize.QuadPart) + L").");
    EmitLog(L"> Installing Cloudflare WARP (UAC prompt)...");

    bool installed = InstallMsiElevated(msi);
    DeleteFileW(msi.c_str());

    if (!installed) {
        EmitLog(L"x WARP installation did not complete.");
        return L"";
    }

    Sleep(1000);
    warp = DetectWarp();
    if (warp.empty()) {
        EmitLog(L"x WARP installed but warp-cli.exe was not found.");
        return L"";
    }

    EmitLog(L"+ Cloudflare WARP installed.");
    EmitLog(L"  " + warp);
    return warp;
}

static bool RunWarpCli(const std::wstring& warp, const std::wstring& args,
                       DWORD* exitCode = nullptr, std::wstring* output = nullptr)
{
    return RunCommand(L"\"" + warp + L"\" --accept-tos " + args, exitCode, output, 60000);
}

static bool RenewWarp(const std::wstring& warp, std::wstring& newIp)
{
    newIp.clear();

    DWORD code = (DWORD)-1;
    std::wstring out;

    EmitLog(L"> Checking the WARP service...");
    RunCommand(L"sc.exe query CloudflareWARP", &code, &out, 15000);
    if (out.find(L"RUNNING") == std::wstring::npos) {
        EmitLog(L"! WARP service is not running. Trying to start it...");
        RunCommand(L"sc.exe start CloudflareWARP", &code, &out, 30000);
        EmitVerbose(L"> sc start CloudflareWARP returned " + std::to_wstring(code) + L".");
        Sleep(3000);
    }
    else {
        EmitLog(L"+ WARP service is running.");
    }

    EmitLog(L"> Renewing the WARP identity...");
    RunWarpCli(warp, L"disconnect", &code, &out);
    EmitVerbose(L"> warp-cli disconnect returned " + std::to_wstring(code) + L".");
    RunWarpCli(warp, L"registration delete", &code, &out);
    EmitVerbose(L"> warp-cli registration delete returned " + std::to_wstring(code) + L".");
    Sleep(2000);

    out.clear();
    RunWarpCli(warp, L"registration new", &code, &out);
    if (code != 0) {
        EmitLog(L"! First registration attempt failed. Retrying in 5 seconds...");
        Sleep(5000);
        out.clear();
        RunWarpCli(warp, L"registration new", &code, &out);
    }
    if (code != 0)
        EmitLog(L"! Registration returned an error. Continuing...");
    else
        EmitLog(L"+ New WARP identity registered.");

    EmitLog(L"> Configuring the WARP proxy (MASQUE, port 40000)...");
    RunWarpCli(warp, L"tunnel protocol set MASQUE", &code, &out);
    EmitVerbose(L"> warp-cli tunnel protocol set MASQUE returned " +
                std::to_wstring(code) + L".");
    RunWarpCli(warp, L"mode proxy", &code, &out);
    EmitVerbose(L"> warp-cli mode proxy returned " + std::to_wstring(code) + L".");
    RunWarpCli(warp, L"proxy port 40000", &code, &out);
    EmitVerbose(L"> warp-cli proxy port 40000 returned " +
                std::to_wstring(code) + L".");
    RunWarpCli(warp, L"connect", &code, &out);
    EmitVerbose(L"> warp-cli connect returned " + std::to_wstring(code) + L".");

    EmitLog(L"> Waiting for the WARP tunnel...");
    bool connected = false;
    int statusPolls = 0;
    for (int i = 0; i < 25; ++i) {
        ++statusPolls;
        out.clear();
        RunWarpCli(warp, L"status", &code, &out);
        if (out.find(L"Status update: Connected") != std::wstring::npos) {
            connected = true;
            break;
        }
        Sleep(1000);
    }

    if (!connected) {
        EmitLog(L"x WARP did not connect in time.");
        EmitLog(L"  Try: warp-cli --accept-tos connect");
        return false;
    }
    EmitLog(L"+ WARP tunnel connected.");
    EmitVerbose(L"> WARP reported Connected after " + std::to_wstring(statusPolls) +
                L" status poll(s).");

    EmitLog(L"> Verifying that traffic egresses through WARP...");
    std::wstring trace;
    bool traceOk = false;
    int tracePolls = 0;
    for (int i = 0; i < 8; ++i) {
        ++tracePolls;
        if (FetchTrace(trace) && trace.find(L"warp=on") != std::wstring::npos) {
            traceOk = true;
            break;
        }
        Sleep(1000);
    }

    if (!traceOk) {
        EmitLog(L"x Proxy check failed: traffic is not going through WARP (warp=off).");
        return false;
    }
    EmitVerbose(L"> WARP trace check passed after " + std::to_wstring(tracePolls) +
                L" attempt(s).");

    newIp = TraceValue(trace, L"ip=");
    if (newIp.empty())
        EmitLog(L"+ WARP is active.");
    else
        EmitLog(L"+ WARP is active. New IP: " + newIp);
    return true;
}

