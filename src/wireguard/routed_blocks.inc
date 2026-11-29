// ---------------------------------------------------------------------------
// WireGuard routed-block settings
// ---------------------------------------------------------------------------

static bool ReadSettingsValue(const wchar_t* section, const wchar_t* key,
                              std::wstring& value)
{
    std::lock_guard<std::recursive_mutex> lock(g_settingsMutex);
    value.clear();
    std::wstring file = SettingsFile();
    if (file.empty())
        return false;

    std::vector<wchar_t> buf(4096, L'\0');
    GetPrivateProfileStringW(section, key, L"", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    value = TrimSpaces(buf.data());
    return !value.empty();
}

static bool IsWireGuardBlockPlaceholder(const std::wstring& text)
{
    return text.find(L"PASTE_") != std::wstring::npos;
}

static bool ReadStoredWireGuardBlock(const std::wstring& config, bool ipv4,
                                     WireGuardBlock& block)
{
    block = WireGuardBlock{};
    if (config.empty())
        return false;

    std::wstring key = BaseName(config);
    if (key.empty())
        return false;

    std::wstring value;
    if (!ReadSettingsValue(L"wireguard.blocks", key.c_str(), value))
        return false;
    if (IsWireGuardBlockPlaceholder(value))
        return false;
    if (!ParseWireGuardBlock(value, ipv4, block))
        return false;

    block.source = WireGuardBlockSource::Stored;
    return true;
}

// Picks the best block for one config. Precedence:
//   1. explicit "# opencode-block = ..." directive in the config
//   2. PostUp/PostDown route prefix that contains an Interface Address
//   3. [wireguard.blocks] entry saved by an earlier run
//   4. legacy [wireguard] randomize fallback
//   5. Interface Address hint (returned for diagnostics only, never rotated)
static bool FindWireGuardBlockForConfig(const std::wstring& config, bool ipv4,
                                        WireGuardBlock& block,
                                        WireGuardBlockSource* source = nullptr,
                                        bool* sawRoutePrefix = nullptr)
{
    block = WireGuardBlock{};
    if (source) *source = WireGuardBlockSource::None;
    if (sawRoutePrefix) *sawRoutePrefix = false;

    WireGuardConfigBlocks parsed;
    std::wstring raw;
    if (!config.empty() && ReadTextFile(config, raw))
        parsed = ReadWireGuardConfigBlocks(raw, ipv4);
    if (sawRoutePrefix)
        *sawRoutePrefix = !parsed.routes.empty();

    if (!parsed.directives.empty()) {
        block = parsed.directives.front();
        block.source = WireGuardBlockSource::Directive;
        if (source) *source = block.source;
        return true;
    }

    WireGuardBlock route;
    if (PickBestRouteBlock(parsed, route)) {
        block = route;
        block.source = WireGuardBlockSource::Route;
        if (source) *source = block.source;
        return true;
    }

    WireGuardBlock stored;
    if (ReadStoredWireGuardBlock(config, ipv4, stored)) {
        block = stored;
        block.source = WireGuardBlockSource::Stored;
        if (source) *source = block.source;
        return true;
    }

    WireGuardBlock settingBlock;
    if (!g_wireGuardRandomize.empty() &&
        !IsWireGuardBlockPlaceholder(g_wireGuardRandomize) &&
        ParseWireGuardBlock(g_wireGuardRandomize, ipv4, settingBlock)) {
        block = settingBlock;
        block.source = WireGuardBlockSource::Setting;
        if (source) *source = block.source;
        return true;
    }

    WireGuardBlock hint;
    if (PickWidestBlock(parsed.addressHints, hint)) {
        hint.source = WireGuardBlockSource::AddressHint;
        block = hint;
        if (source) *source = block.source;
    }
    return false;
}

static void RefreshWireGuardUi()
{
    if (g_main)
        PostMessageW(g_main, WM_APP_REFRESH, 0, 0);
}

// Saves an automatically detected block so the next run and the UI can use it
// without re-parsing the config. Also replaces an old "PASTE_..." placeholder.
static void PersistWireGuardBlock(const std::wstring& config,
                                  const WireGuardBlock& block)
{
    std::lock_guard<std::recursive_mutex> lock(g_settingsMutex);
    if (config.empty() || !block.valid || block.prefix.empty())
        return;

    std::wstring file = SettingsFile();
    if (file.empty())
        return;

    const std::wstring key = BaseName(config);
    if (key.empty())
        return;

    std::wstring existing;
    ReadSettingsValue(L"wireguard.blocks", key.c_str(), existing);
    if (_wcsicmp(existing.c_str(), block.prefix.c_str()) != 0) {
        if (WritePrivateProfileStringW(L"wireguard.blocks", key.c_str(),
                                       block.prefix.c_str(), file.c_str())) {
            EmitLog(L"+ Routed block saved to settings.ini: " + key + L"=" +
                    block.prefix + L".");
        }
        else {
            EmitLog(L"! Could not save the routed block to settings.ini.");
        }
    }

    // Only clear the legacy placeholder once every usable config has a real
    // block; otherwise it still describes the config that needs one.
    bool allHaveBlocks = true;
    for (const WireGuardConfigEntry& entry : ListWireGuardConfigs()) {
        if (!entry.usable)
            continue;
        WireGuardBlock stored;
        if (!ReadStoredWireGuardBlock(entry.path, block.ipv4, stored)) {
            allHaveBlocks = false;
            break;
        }
    }

    std::wstring randomize;
    if (allHaveBlocks &&
        ReadSettingsValue(L"wireguard", L"randomize", randomize) &&
        IsWireGuardBlockPlaceholder(randomize)) {
        WritePrivateProfileStringW(L"wireguard", L"randomize", nullptr, file.c_str());
        g_wireGuardRandomize.clear();
        EmitLog(L"+ Removed the routed-block placeholder from settings.ini.");
    }

    // Keep the old single-config layout readable. With several configs the
    // per-config [wireguard.blocks] section is the only unambiguous place.
    int usableConfigs = 0;
    for (const WireGuardConfigEntry& entry : ListWireGuardConfigs()) {
        if (entry.usable)
            ++usableConfigs;
    }
    if (usableConfigs <= 1) {
        ReadSettingsValue(L"wireguard", L"randomize", randomize);
        if (randomize.empty() || IsWireGuardBlockPlaceholder(randomize)) {
            WritePrivateProfileStringW(L"wireguard", L"randomize",
                                       block.prefix.c_str(), file.c_str());
        }
    }

    RefreshWireGuardUi();
}

// Removes a stale [wireguard.blocks] entry when an imported config is meant to
// fall back to its own Address entries.
static void ClearStoredWireGuardBlock(const std::wstring& config)
{
    std::lock_guard<std::recursive_mutex> lock(g_settingsMutex);
    if (config.empty())
        return;

    std::wstring file = SettingsFile();
    std::wstring key = BaseName(config);
    if (file.empty() || key.empty())
        return;

    std::wstring existing;
    if (ReadSettingsValue(L"wireguard.blocks", key.c_str(), existing)) {
        WritePrivateProfileStringW(L"wireguard.blocks", key.c_str(), nullptr,
                                   file.c_str());
        EmitLog(L"+ Removed the routed block for " + key +
                L" from settings.ini; the config Address is used as-is.");
    }
    RefreshWireGuardUi();
}

// Warn before writing the placeholder. Address hints are shown only as a
// suggestion; they never enable rotation on their own.
static void WarnMissingWireGuardBlock(const std::wstring& config, bool ipv4,
                                      const WireGuardBlock& hint,
                                      bool sawRoutePrefix)
{
    std::lock_guard<std::recursive_mutex> lock(g_settingsMutex);
    const std::wstring name = BaseName(config);
    const std::wstring example = ipv4 ? L"10.0.0.0/24"
                                      : L"2001:db8::/32";

    EmitLog(std::wstring(L"! No routed ") + (ipv4 ? L"IPv4" : L"IPv6") +
            L" block advertised in " + name + L".");
    if (sawRoutePrefix)
        EmitLog(L"  PostUp/PostDown has a route prefix, but none contains this "
                L"config's Interface Address.");
    else
        EmitLog(L"  PostUp/PostDown has no route prefix the launcher can use.");
    if (hint.valid && !hint.prefix.empty())
        EmitLog(L"  Interface Address suggests " + hint.prefix +
                L", but an address is not proof that the provider routes the "
                L"whole block.");
    EmitLog(L"  Address rotation stays off for this run; the config Address is "
            L"used as-is.");
    EmitLog(L"  To enable it, put the routed prefix in settings.ini:");
    EmitLog(L"    [wireguard] randomize=" + example);
    EmitLog(L"  or add this line to " + name + L":");
    EmitLog(L"    # opencode-block = " + example);

    std::wstring file = SettingsFile();
    if (file.empty())
        return;
    std::wstring existing;
    if (ReadSettingsValue(L"wireguard", L"randomize", existing)) {
        if (!IsWireGuardBlockPlaceholder(existing)) {
            WireGuardBlock parsed;
            if (!ParseWireGuardBlock(existing, ipv4, parsed)) {
                EmitLog(L"! [wireguard] randomize is not a usable " +
                        std::wstring(ipv4 ? L"IPv4" : L"IPv6") +
                        L" prefix: " + existing);
            }
        }
        return;
    }
    if (WritePrivateProfileStringW(L"wireguard", L"randomize",
                                   L"PASTE_YOUR_ROUTED_PREFIX", file.c_str())) {
        EmitLog(L"  Placeholder added: [wireguard] "
                L"randomize=PASTE_YOUR_ROUTED_PREFIX");
    }
}

// UI helper: with a specific selection use that config; in random mode prefer
// any config that has a rotatable block so the unique toggle is meaningful.
static bool FindWireGuardBlock(bool ipv4, WireGuardBlock& block)
{
    block = WireGuardBlock{};

    std::wstring active;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        active = g_wireGuardActiveConfig;
    }

    std::wstring selection;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        selection = g_wireGuardSelection;
    }
    bool random = selection.empty() ||
                  _wcsicmp(selection.c_str(), L"random") == 0;

    if (!random) {
        std::vector<WireGuardConfigEntry> entries = ListWireGuardConfigs();
        for (const WireGuardConfigEntry& entry : entries) {
            if (_wcsicmp(entry.name.c_str(), selection.c_str()) == 0)
                return FindWireGuardBlockForConfig(entry.path, ipv4, block);
        }
        if (!active.empty())
            return FindWireGuardBlockForConfig(active, ipv4, block);
        return false;
    }

    std::vector<WireGuardConfigEntry> entries = ListWireGuardConfigs();
    if (entries.empty()) {
        if (!active.empty())
            return FindWireGuardBlockForConfig(active, ipv4, block);
        return false;
    }

    WireGuardBlock first;
    bool haveFirst = false;
    for (const WireGuardConfigEntry& entry : entries) {
        WireGuardBlock candidate;
        if (!FindWireGuardBlockForConfig(entry.path, ipv4, candidate))
            continue;
        if (candidate.rotatable) {
            block = candidate;
            return true;
        }
        if (!haveFirst) {
            first = candidate;
            haveFirst = true;
        }
    }
    if (haveFirst) {
        block = first;
        return true;
    }
    return false;
}

static constexpr wchar_t kWireGuardConfigTemplate[] =
    L"[Interface]\r\n"
    L"# Paste your whole IPv6-only WireGuard config here, then save this file.\r\n"
    L"# To rotate addresses, include your provider's PostUp route or add:\r\n"
    L"# opencode-block = 2001:db8::/32\r\n"
    L"PrivateKey = PASTE_YOUR_PRIVATE_KEY\r\n"
    L"Address = PASTE_YOUR_IPV6_ADDRESS/64\r\n"
    L"DNS = 2606:4700:4700::1111\r\n"
    L"\r\n"
    L"[Peer]\r\n"
    L"PublicKey = PASTE_YOUR_PEER_PUBLIC_KEY\r\n"
    L"AllowedIPs = ::/0\r\n"
    L"Endpoint = HOST:PORT\r\n"
    L"PersistentKeepalive = 25\r\n";

static constexpr wchar_t kWireGuardReadme[] =
    L"OpenCode Launcher - WireGuard configs\r\n"
    L"\r\n"
    L"Put one or more .conf files in this folder. By default the launcher\r\n"
    L"picks one at random per Start (and a different one on Change IP).\r\n"
    L"Use the Config button in the launcher to pin a specific file.\r\n"
    L"\r\n"
    L"Each config may route a different IPv6 block. The launcher reads the\r\n"
    L"block from PostUp/PostDown route commands or a directive, for example:\r\n"
    L"  PostUp = ip -6 route add unreachable 2001:db8::/32\r\n"
    L"  # opencode-block = 2001:db8::/32\r\n"
    L"\r\n"
    L"Use Config > + Import config... to paste a provider config (UnioHost,\r\n"
    L"Route64 or Custom). An Interface Address alone is only a hint.\r\n"
    L"\r\n"
    L"settings.ini:\r\n"
    L"  [wireguard]\r\n"
    L"  select=random          ; or a file name such as config2.conf\r\n";

// The config folder is created on first run. When it has no .conf files and
// there is no legacy single-file config, an editable template is left behind.
static void EnsureWireGuardConfigTemplate()
{
    std::wstring exeDir = ExeDirectory();
    if (exeDir.empty())
        return;

    std::wstring dir = WireGuardConfigDir();
    CreateDirectoryW(dir.c_str(), nullptr);

    std::wstring readme = dir + L"\\README.txt";
    if (!FileExists(readme))
        WriteTextFile(readme, kWireGuardReadme);

    std::vector<WireGuardConfigEntry> configs = ListWireGuardConfigs();
    if (!configs.empty()) {
        EmitVerbose(L"> WireGuard configs found: " +
                    std::to_wstring(configs.size()) + L" in " + dir + L".");
        return;
    }

    std::wstring example = dir + L"\\example.conf";
    if (!FileExists(example)) {
        if (WriteTextFile(example, kWireGuardConfigTemplate))
            EmitVerbose(L"+ Created the WireGuard config template: " + example);
        else
            EmitVerbose(L"! Could not create the WireGuard config template: " + example);
    }
}

static std::wstring DetectWireProxyExe()
{
    std::wstring exeDir = ExeDirectory();
    std::wstring state = WireGuardStateDir();
    std::wstring candidates[] = {
        exeDir + L"\\wireproxy.exe",
        state + L"\\wireproxy.exe"
    };
    for (const std::wstring& candidate : candidates) {
        if (!candidate.empty() && FileExists(candidate))
            return candidate;
    }
    return FindOnPath(L"wireproxy.exe");
}

static bool Sha256File(const std::wstring& path, std::wstring& hex)
{
    hex.clear();

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectSize = 0;
    DWORD hashSize = 0;
    DWORD result = 0;
    bool ok = false;
    std::vector<BYTE> object;
    std::vector<BYTE> digest;

    NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                                  nullptr, 0);
    if (BCRYPT_SUCCESS(status) &&
        BCRYPT_SUCCESS(BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                                         (PUCHAR)&objectSize, sizeof(objectSize),
                                         &result, 0)) &&
        BCRYPT_SUCCESS(BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
                                         (PUCHAR)&hashSize, sizeof(hashSize),
                                         &result, 0))) {
        object.resize(objectSize);
        digest.resize(hashSize);
        status = BCryptCreateHash(algorithm, &hash, object.data(), objectSize,
                                  nullptr, 0, 0);
        if (BCRYPT_SUCCESS(status)) {
            ok = true;
            BYTE buffer[65536];
            for (;;) {
                DWORD read = 0;
                if (!ReadFile(file, buffer, sizeof(buffer), &read, nullptr) || read == 0)
                    break;
                if (!BCRYPT_SUCCESS(BCryptHashData(hash, buffer, read, 0))) {
                    ok = false;
                    break;
                }
            }
            if (ok &&
                !BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), hashSize, 0)))
                ok = false;
        }
    }

    if (hash)
        BCryptDestroyHash(hash);
    if (algorithm)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);

    if (!ok)
        return false;

    static const wchar_t digits[] = L"0123456789abcdef";
    hex.reserve(digest.size() * 2);
    for (BYTE byte : digest) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 0x0F]);
    }
    return true;
}

static std::wstring LauncherVersionText()
{
    std::wstring exe = ExeDirectory() + L"\\OpenCodeLauncher.exe";
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &handle);
    if (!size)
        return L"(unknown)";

    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data()))
        return L"(unknown)";

    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", (LPVOID*)&info, &length) || !info)
        return L"(unknown)";

    wchar_t buf[64]{};
    swprintf_s(buf, L"%u.%u.%u.%u",
               HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
               HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return buf;
}

static std::wstring FormatBytes(unsigned long long bytes)
{
    wchar_t buf[64]{};
    if (bytes >= 1024ull * 1024ull * 1024ull)
        swprintf_s(buf, L"%.2f GiB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ull * 1024ull)
        swprintf_s(buf, L"%.2f MiB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024ull)
        swprintf_s(buf, L"%.2f KiB", (double)bytes / 1024.0);
    else
        swprintf_s(buf, L"%llu B", bytes);
    return buf;
}

static std::wstring OsVersionText()
{
    struct OsVersionInfo
    {
        ULONG size;
        ULONG major;
        ULONG minor;
        ULONG build;
        ULONG platform;
        WCHAR servicePack[128];
    };

    using RtlGetVersionFn = LONG(WINAPI*)(OsVersionInfo*);
    OsVersionInfo info{};
    info.size = sizeof(info);

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll
                             ? (RtlGetVersionFn)GetProcAddress(ntdll, "RtlGetVersion")
                             : nullptr;
    if (!rtlGetVersion || rtlGetVersion(&info) != 0)
        return L"(unknown)";

    wchar_t buf[96]{};
    swprintf_s(buf, L"%lu.%lu build %lu", info.major, info.minor, info.build);
    return buf;
}

static std::wstring SystemProxyText()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                      0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return L"(unavailable)";

    DWORD enable = 0;
    DWORD size = sizeof(enable);
    RegQueryValueExW(key, L"ProxyEnable", nullptr, nullptr, (LPBYTE)&enable, &size);

    wchar_t server[512]{};
    size = sizeof(server) - sizeof(wchar_t);
    RegQueryValueExW(key, L"ProxyServer", nullptr, nullptr, (LPBYTE)server, &size);

    wchar_t pac[512]{};
    size = sizeof(pac) - sizeof(wchar_t);
    RegQueryValueExW(key, L"AutoConfigURL", nullptr, nullptr, (LPBYTE)pac, &size);
    RegCloseKey(key);

    std::wstring text = std::wstring(L"enabled=") + (enable ? L"yes" : L"no");
    if (server[0])
        text += L", server=" + std::wstring(server);
    if (pac[0])
        text += L", pac=" + std::wstring(pac);
    return text;
}

// Expensive: only runs when the file level actually enables DEBUG or lower.
static void LogSessionHeader()
{
    LogModuleScope scope(L"session");

    LOG_INFO(L"Launcher version: " + LauncherVersionText() +
             L"; build: " + std::wstring(LAUNCHER_WIDEN(__DATE__)) + L" " +
             std::wstring(LAUNCHER_WIDEN(__TIME__)) +
             L"; runtime: MSVC C++ (" + std::to_wstring(_MSC_VER) + L").");
    LOG_INFO(L"Operating system: " + OsVersionText() + L"; architecture: " +
             (sizeof(void*) == 8 ? std::wstring(L"x64") : std::wstring(L"x86")) +
             L"; uptime: " + FormatDuration(GetTickCount64()) + L".");

    wchar_t user[256]{};
    DWORD userLength = 256;
    if (GetUserNameW(user, &userLength)) {
        wchar_t locale[96]{};
        std::wstring localeText = GetUserDefaultLocaleName(locale, 96) > 0
                                      ? std::wstring(locale)
                                      : std::wstring(L"(unknown)");
        LOG_INFO(L"User: " + std::wstring(user) + L"; locale: " + localeText +
                 L"; UI language: " +
                 std::to_wstring(GetUserDefaultUILanguage()) + L".");
    }

    TIME_ZONE_INFORMATION tz{};
    DWORD tzId = GetTimeZoneInformation(&tz);
    LOG_INFO(L"Time zone: " + std::wstring(tz.StandardName[0] ? tz.StandardName : L"(unknown)") +
             L"; UTC offset: " + std::to_wstring(-tz.Bias) + L" min; daylight: " +
             std::to_wstring(tzId == TIME_ZONE_ID_DAYLIGHT ? 1 : 0) + L"; window scale: " +
             std::to_wstring(g_scale) + L".");

    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        LOG_DEBUG(L"Physical memory: " + FormatBytes(memory.ullTotalPhys) +
                  L" total, " + FormatBytes(memory.ullAvailPhys) + L" free.");
    }

    wchar_t temp[512]{};
    DWORD tempLength = GetTempPathW(512, temp);
    if (tempLength > 0) {
        ULARGE_INTEGER freeBytes{};
        ULARGE_INTEGER totalBytes{};
        if (GetDiskFreeSpaceExW(temp, &freeBytes, &totalBytes, nullptr))
            LOG_DEBUG(L"Temp volume (" + std::wstring(temp) + L"): " +
                      FormatBytes(freeBytes.QuadPart) + L" free of " +
                      FormatBytes(totalBytes.QuadPart) + L".");
    }
    {
        std::wstring dir = ExeDirectory();
        ULARGE_INTEGER freeBytes{};
        ULARGE_INTEGER totalBytes{};
        if (!dir.empty() && GetDiskFreeSpaceExW(dir.c_str(), &freeBytes, &totalBytes, nullptr))
            LOG_DEBUG(L"Launcher volume (" + dir + L"): " +
                      FormatBytes(freeBytes.QuadPart) + L" free of " +
                      FormatBytes(totalBytes.QuadPart) + L".");
    }

    LOG_DEBUG(L"System proxy: " + SystemProxyText() + L".");

    if (g_logLevelFile.load() <= kLogDebug) {
        ULONG size = 16 * 1024;
        std::vector<BYTE> buffer(size);
        ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST |
                      GAA_FLAG_SKIP_MULTICAST;
        ULONG result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                            (IP_ADAPTER_ADDRESSES*)buffer.data(),
                                            &size);
        if (result == ERROR_BUFFER_OVERFLOW) {
            buffer.resize(size);
            result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                          (IP_ADAPTER_ADDRESSES*)buffer.data(), &size);
        }
        if (result == NO_ERROR) {
            for (auto* adapter = (IP_ADAPTER_ADDRESSES*)buffer.data(); adapter;
                 adapter = adapter->Next) {
                if (adapter->OperStatus != IfOperStatusUp)
                    continue;

                int v4 = 0;
                int v6 = 0;
                for (auto* unicast = adapter->FirstUnicastAddress; unicast;
                     unicast = unicast->Next) {
                    if (unicast->Address.lpSockaddr &&
                        unicast->Address.lpSockaddr->sa_family == AF_INET)
                        ++v4;
                    else if (unicast->Address.lpSockaddr &&
                             unicast->Address.lpSockaddr->sa_family == AF_INET6)
                        ++v6;
                }

                int gateways = 0;
                for (auto* gateway = adapter->FirstGatewayAddress; gateway;
                     gateway = gateway->Next)
                    ++gateways;

                int dns = 0;
                for (auto* server = adapter->FirstDnsServerAddress; server;
                     server = server->Next)
                    ++dns;

                LOG_DEBUG(L"Adapter: " + std::wstring(adapter->FriendlyName) +
                          L"; IPv4 addresses=" + std::to_wstring(v4) +
                          L", IPv6 addresses=" + std::to_wstring(v6) +
                          L", gateways=" + std::to_wstring(gateways) +
                          L", DNS servers=" + std::to_wstring(dns) + L".");
            }
        }

        auto logFileFingerprint = [](const wchar_t* label, const std::wstring& path) {
            WIN32_FILE_ATTRIBUTE_DATA info{};
            if (!path.empty() &&
                GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
                unsigned long long bytes =
                    ((unsigned long long)info.nFileSizeHigh << 32) | info.nFileSizeLow;
                std::wstring hash;
                Sha256File(path, hash);
                LOG_DEBUG(std::wstring(label) + L": " + path + L" (" +
                          std::to_wstring(bytes) + L" bytes, sha256=" +
                          (hash.empty() ? std::wstring(L"(unavailable)") : hash) + L").");
            }
            else {
                LOG_DEBUG(std::wstring(label) + L": " + path + L" (missing).");
            }
        };

        logFileFingerprint(L"wireproxy binary", DetectWireProxyExe());
        logFileFingerprint(L"used-/64 state", BlockStateFile(false));
        logFileFingerprint(L"used-IP state", BlockStateFile(true));
        for (const WireGuardConfigEntry& entry : ListWireGuardConfigs()) {
            logFileFingerprint(L"WireGuard config",
                               WireGuardConfigDir() + L"\\" + entry.name);
        }
    }
}

static bool WriteEmbeddedResourceToFile(int id, const std::wstring& path)
{
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource)
        return false;

    DWORD size = SizeofResource(nullptr, resource);
    HGLOBAL loaded = LoadResource(nullptr, resource);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || size == 0)
        return false;

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    BOOL ok = WriteFile(file, data, size, &written, nullptr);
    CloseHandle(file);
    if (!ok || written != size) {
        DeleteFileW(path.c_str());
        return false;
    }
    return true;
}

static std::wstring EnsureWireProxy()
{
    EmitLog(L"> Checking the userspace WireGuard proxy...");

    std::wstring exe = DetectWireProxyExe();
    if (!exe.empty()) {
        EmitLog(L"+ wireproxy found.");
        EmitLog(L"  " + exe);
        return exe;
    }

    std::wstring dir = WireGuardStateDir();
    if (dir.empty()) {
        EmitLog(L"x Could not create the wireproxy state directory.");
        return L"";
    }

    // Preferred path: the executable carries wireproxy as an embedded resource,
    // so no network access is needed.
    std::wstring embedded = dir + L"\\wireproxy.exe";
    if (WriteEmbeddedResourceToFile(IDR_WIREPROXY, embedded)) {
        g_wireProxyExtractedPath = embedded;
        EmitLog(L"+ Bundled wireproxy extracted.");
        EmitLog(L"  " + embedded);
        return embedded;
    }

    EmitLog(L"! Bundled wireproxy is missing. Downloading it once...");
    std::wstring archive = dir + L"\\wireproxy_download.tar.gz";
    DeleteFileW(archive.c_str());

    bool downloaded = WinHttpDownload(kWireProxyDownloadUrl, archive);
    if (!downloaded) {
        EmitLog(L"x Could not download wireproxy.");
        EmitLog(L"  Download it manually and put wireproxy.exe next to OpenCodeLauncher.exe:");
        EmitLog(L"  https://github.com/windtf/wireproxy/releases");
        DeleteFileW(archive.c_str());
        return L"";
    }

    std::wstring hash;
    if (!Sha256File(archive, hash) || _wcsicmp(hash.c_str(), kWireProxyDownloadHash) != 0) {
        EmitLog(L"x wireproxy download failed its SHA-256 check.");
        DeleteFileW(archive.c_str());
        return L"";
    }
    EmitLog(L"+ wireproxy download verified.");

    std::wstring tar = FindOnPath(L"tar.exe");
    if (tar.empty()) {
        std::wstring systemRoot = GetEnv(L"SystemRoot");
        if (!systemRoot.empty())
            tar = systemRoot + L"\\System32\\tar.exe";
    }
    if (tar.empty() || !FileExists(tar)) {
        EmitLog(L"x tar.exe was not found; cannot extract wireproxy.");
        DeleteFileW(archive.c_str());
        return L"";
    }

    DWORD code = (DWORD)-1;
    std::wstring out;
    std::wstring command = L"\"" + tar + L"\" -xzf \"" + archive + L"\" -C \"" + dir + L"\"";
    RunCommand(command, &code, &out, 120000);
    DeleteFileW(archive.c_str());
    if (code != 0) {
        EmitLog(L"x Could not extract wireproxy.");
        EmitCommandOutput(out);
        return L"";
    }

    exe = DetectWireProxyExe();
    if (exe.empty()) {
        EmitLog(L"x wireproxy.exe was not found after extraction.");
        return L"";
    }

    EmitLog(L"+ wireproxy installed.");
    EmitLog(L"  " + exe);
    return exe;
}

static void StopWireGuardProxy()
{
    if (g_wireProxyProcess) {
        EmitVerbose(L"> Stopping wireproxy (PID " + std::to_wstring(g_wireProxyPid) +
                    L", proxy port " + std::to_wstring(g_wireProxyPort) + L")...");
        TerminateProcess(g_wireProxyProcess, 0);
        WaitForSingleObject(g_wireProxyProcess, 3000);
        CloseHandle(g_wireProxyProcess);
        g_wireProxyProcess = nullptr;
        EmitVerbose(L"+ wireproxy stopped.");
    }
    if (g_wireProxyJob) {
        CloseHandle(g_wireProxyJob);
        g_wireProxyJob = nullptr;
    }
    g_wireProxyPid = 0;
    g_wireProxyRunning.store(false);
}

static bool FetchHttpText(const wchar_t* host, INTERNET_PORT port, const wchar_t* path,
                          bool secure, const wchar_t* proxy, std::wstring& body,
                          int timeoutMs = 0);

static bool MetricsShowHandshake(const std::wstring& metrics)
{
    size_t pos = metrics.find(L"last_handshake_time_sec=");
    if (pos == std::wstring::npos)
        return false;
    pos += wcslen(L"last_handshake_time_sec=");
    size_t end = metrics.find_first_of(L"\r\n", pos);
    std::wstring value = metrics.substr(
        pos, end == std::wstring::npos ? std::wstring::npos : end - pos);
    wchar_t* stop = nullptr;
    unsigned long long seconds = _wcstoui64(value.c_str(), &stop, 10);
    return stop && *stop == L'\0' && seconds > 0;
}

// Reads a "key=value" line out of wireproxy's /metrics text.
static std::wstring MetricValue(const std::wstring& metrics, const wchar_t* key)
{
    size_t pos = metrics.find(key);
    if (pos == std::wstring::npos)
        return L"";
    pos += wcslen(key);
    size_t end = metrics.find_first_of(L"\r\n", pos);
    return metrics.substr(
        pos, end == std::wstring::npos ? std::wstring::npos : end - pos);
}

// Finds the peer Endpoint in the already normalised config, for diagnostics.
static std::wstring ConfigEndpoint(const std::wstring& config)
{
    size_t start = 0;
    while (start <= config.size()) {
        size_t end = config.find(L'\n', start);
        std::wstring line = TrimLine(config.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (line.rfind(L"Endpoint", 0) == 0) {
            size_t eq = line.find(L'=');
            if (eq != std::wstring::npos)
                return TrimSpaces(line.substr(eq + 1));
        }
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
    return L"";
}

// Tailscale hands out IPv4 addresses from 100.64.0.0/10.
static bool IsTailscaleIpv4(const std::wstring& host)
{
    IN_ADDR parsed{};
    if (InetPtonW(AF_INET, host.c_str(), &parsed) != 1)
        return false;
    unsigned long value = ntohl(parsed.S_un.S_addr);
    return value >= 0x64400000UL && value <= 0x647FFFFFUL;
}

static std::wstring FindTailscaleExe()
{
    std::wstring programFiles = GetEnv(L"ProgramFiles");
    std::wstring programFilesX86 = GetEnv(L"ProgramFiles(x86)");
    std::wstring candidates[] = {
        programFiles + L"\\Tailscale\\tailscale.exe",
        programFilesX86 + L"\\Tailscale\\tailscale.exe"
    };
    for (const std::wstring& candidate : candidates) {
        if (FileExists(candidate))
            return candidate;
    }
    return L"";
}

// Some setups only pass tailnet traffic over the peer's IPv6 address (an IPv4
// VPN client owning the default route, or a peer firewall that IPv4 never
// crosses). The tailnet IPv6 address of a peer is stable, so read it from
// `tailscale status --json` instead of guessing.
static std::wstring TailscalePeerIpv6(const std::wstring& ipv4)
{
    std::wstring exe = FindTailscaleExe();
    if (exe.empty())
        return L"";

    DWORD code = (DWORD)-1;
    std::wstring out;
    if (!RunCommand(L"\"" + exe + L"\" status --json", &code, &out, 15000) || code != 0)
        return L"";
    if (out.find(L"\"" + ipv4 + L"/32\"") == std::wstring::npos)
        return L"";

    size_t needle = out.find(L"\"" + ipv4 + L"/32\"");
    size_t start = needle + ipv4.size() + 6; // past "<ip>/32"
    size_t limit = out.size() < start + 300 ? out.size() : start + 300;
    size_t v6 = out.find(L"fd7a:", start);
    if (v6 == std::wstring::npos || v6 > limit)
        return L"";

    size_t end = out.find_first_of(L"\"/\\", v6);
    if (end == std::wstring::npos)
        return L"";
    std::wstring value = out.substr(v6, end - v6);
    if (value.find(L':') == std::wstring::npos)
        return L"";
    return value;
}

// Rewrites "Endpoint = 100.x.y.z:port" to the peer's tailnet IPv6 form.
static bool RewriteEndpointToTailscaleIpv6(std::wstring& config)
{
    size_t start = 0;
    for (;;) {
        size_t end = config.find(L'\n', start);
        size_t length = end == std::wstring::npos ? std::wstring::npos : end - start;
        std::wstring line = config.substr(start, length);
        std::wstring trimmed = TrimLine(line);

        if (trimmed.rfind(L"Endpoint", 0) == 0) {
            size_t eq = line.find(L'=');
            if (eq == std::wstring::npos)
                return false;

            std::wstring value = TrimSpaces(line.substr(eq + 1));
            if (value.empty() || value[0] == L'[')
                return false;

            size_t colon = value.rfind(L':');
            if (colon == std::wstring::npos)
                return false;

            std::wstring host = value.substr(0, colon);
            std::wstring port = value.substr(colon);
            if (!IsTailscaleIpv4(host))
                return false;

            std::wstring v6 = TailscalePeerIpv6(host);
            if (v6.empty())
                return false;

            std::wstring replacement = line.substr(0, eq) + L" = [" + v6 + L"]" + port;
            config.replace(start, length, replacement);
            return true;
        }

        if (end == std::wstring::npos)
            return false;
        start = end + 1;
    }
}

static void RememberWireProxyOutput(const std::wstring& line)
{
    std::lock_guard<std::mutex> lock(g_wireProxyOutputMutex);
    g_wireProxyOutputTail.push_back(line);
    while (g_wireProxyOutputTail.size() > 50)
        g_wireProxyOutputTail.pop_front();
}

static std::vector<std::wstring> WireProxyOutputTail()
{
    std::lock_guard<std::mutex> lock(g_wireProxyOutputMutex);
    return std::vector<std::wstring>(g_wireProxyOutputTail.begin(),
                                     g_wireProxyOutputTail.end());
}

// Drains one inherited pipe until the child closes it, tagging every line with
// the stream it came from. Runs at DEBUG, so it costs nothing at higher levels
// beyond the pipe read itself.
static void PipeReaderLoop(HANDLE readPipe, const wchar_t* tag)
{
    std::string pending;
    char buffer[4096];

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(readPipe, buffer, sizeof(buffer), &read, nullptr) || read == 0)
            break;

        pending.append(buffer, read);

        size_t pos = 0;
        while ((pos = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, pos);
            pending.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            std::wstring wide = std::wstring(L"[") + tag + L"] " + BytesToWide(line);
            RememberWireProxyOutput(wide);
            LogAt(kLogDebug, L"PipeReaderLoop", wide, false);
        }

        if (pending.size() > 8192) {
            std::wstring wide = std::wstring(L"[") + tag + L"] " +
                                BytesToWide(pending);
            RememberWireProxyOutput(wide);
            LogAt(kLogDebug, L"PipeReaderLoop", wide, false);
            pending.clear();
        }
    }

    if (!pending.empty()) {
        std::wstring wide = std::wstring(L"[") + tag + L"] " +
                            BytesToWide(pending);
        RememberWireProxyOutput(wide);
        LogAt(kLogDebug, L"PipeReaderLoop", wide, false);
    }

    CloseHandle(readPipe);
}

static bool StartWireGuardProxyOnce(const std::wstring& wgConfigText,
                                    std::wstring& proxyHostPort, std::wstring& error,
                                    int fixedProxyPort = 0, int fixedHealthPort = 0)
{
    proxyHostPort.clear();
    error.clear();

    StopWireGuardProxy();

    std::wstring exe = EnsureWireProxy();
    if (exe.empty()) {
        error = L"wireproxy is not available.";
        return false;
    }

    std::wstring dir = WireGuardStateDir();
    if (dir.empty()) {
        error = L"Could not create the wireproxy state directory.";
        return false;
    }

    int proxyPort = fixedProxyPort;
    int healthPort = fixedHealthPort;
    if (!proxyPort || !healthPort) {
        proxyPort = 0;
        healthPort = 0;
        for (int attempt = 0; attempt < 40; ++attempt) {
            int candidate = FindFreeTcpPort();
            if (!candidate || candidate == 40000)
                continue;
            if (!proxyPort) {
                proxyPort = candidate;
                continue;
            }
            if (candidate != proxyPort) {
                healthPort = candidate;
                break;
            }
        }
    }
    if (!proxyPort || !healthPort) {
        error = L"Could not find free local ports for wireproxy "
                L"(Cloudflare WARP keeps 127.0.0.1:40000).";
        return false;
    }
    EmitVerbose(L"> wireproxy ports: proxy 127.0.0.1:" + std::to_wstring(proxyPort) +
                L", health 127.0.0.1:" + std::to_wstring(healthPort) + L".");

    g_wireProxyConfigPath = dir + L"\\wireproxy.conf";
    std::wstring config = wgConfigText;
    if (!config.empty() && config.back() != L'\n')
        config += L"\r\n";
    config += L"\r\n[http]\r\n"
              L"BindAddress = 127.0.0.1:" + std::to_wstring(proxyPort) + L"\r\n";
    if (!WriteTextFile(g_wireProxyConfigPath, config)) {
        error = L"Could not write the wireproxy config.";
        return false;
    }
    EmitVerbose(L"> wireproxy config written: " + g_wireProxyConfigPath);
    EmitVerbose(L"> Generated wireproxy config (secrets redacted):");
    {
        size_t start = 0;
        while (start <= config.size()) {
            size_t end = config.find(L'\n', start);
            std::wstring line = TrimLine(config.substr(
                start, end == std::wstring::npos ? std::wstring::npos : end - start));
            if (!line.empty())
                EmitVerbose(L"  | " + line);
            if (end == std::wstring::npos)
                break;
            start = end + 1;
        }
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                     &limit, sizeof(limit))) {
            CloseHandle(job);
            job = nullptr;
        }
    }
    EmitVerbose(job ? L"+ wireproxy job object created (kill on launcher close)."
                    : L"! Could not create a job object for wireproxy.");

    std::wstring command = L"\"" + exe + L"\" -c \"" + g_wireProxyConfigPath +
                           L"\" -s -i 127.0.0.1:" + std::to_wstring(healthPort);
    EmitVerbose(L"> wireproxy working directory: " + dir);
    EmitVerbose(L"> wireproxy creation flags: CREATE_NO_WINDOW | CREATE_SUSPENDED; inherited handles: no.");
    EmitVerbose(L"> wireproxy command: " + command);

    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;

    HANDLE outRead = INVALID_HANDLE_VALUE;
    HANDLE outWrite = INVALID_HANDLE_VALUE;
    HANDLE errRead = INVALID_HANDLE_VALUE;
    HANDLE errWrite = INVALID_HANDLE_VALUE;

    bool capture = CreatePipe(&outRead, &outWrite, &inherit, 0) != 0;
    if (capture)
        capture = CreatePipe(&errRead, &errWrite, &inherit, 0) != 0;
    if (capture) {
        SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);
        LOG_DEBUG(L"wireproxy output capture enabled (stdout and stderr pipes).");
    }
    else {
        if (outRead != INVALID_HANDLE_VALUE) CloseHandle(outRead);
        if (outWrite != INVALID_HANDLE_VALUE) CloseHandle(outWrite);
        if (errRead != INVALID_HANDLE_VALUE) CloseHandle(errRead);
        if (errWrite != INVALID_HANDLE_VALUE) CloseHandle(errWrite);
        LOG_WARN(L"Could not create the wireproxy output pipes; child output will not be captured.");
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    if (capture) {
        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdOutput = outWrite;
        si.hStdError = errWrite;
        si.hStdInput = nullptr;
    }

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr,
                        capture ? TRUE : FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, dir.c_str(),
                        &si, &pi)) {
        DWORD lastError = GetLastError();
        if (capture) {
            CloseHandle(outRead);
            CloseHandle(outWrite);
            CloseHandle(errRead);
            CloseHandle(errWrite);
        }
        if (job)
            CloseHandle(job);
        error = L"Could not start wireproxy (error " + std::to_wstring(lastError) + L").";
        return false;
    }

    if (capture) {
        CloseHandle(outWrite);
        CloseHandle(errWrite);
        std::thread(PipeReaderLoop, outRead, L"wireproxy:out").detach();
        std::thread(PipeReaderLoop, errRead, L"wireproxy:err").detach();
    }

    BOOL assignedToJob = job ? AssignProcessToJobObject(job, pi.hProcess) : FALSE;
    DWORD previousSuspendCount = ResumeThread(pi.hThread);
    EmitVerbose(L"> wireproxy job assignment: " +
                (assignedToJob ? std::wstring(L"yes") : std::wstring(L"no")) +
                L"; previous suspend count: " +
                std::to_wstring(previousSuspendCount) + L".");
    CloseHandle(pi.hThread);

    g_wireProxyProcess = pi.hProcess;
    g_wireProxyJob = job;
    g_wireProxyPid = pi.dwProcessId;
    g_wireProxyRunning.store(true);
    g_wireProxyPort = proxyPort;
    g_wireProxyHealthPort = healthPort;

    proxyHostPort = L"127.0.0.1:" + std::to_wstring(proxyPort);
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        g_routeProxy = proxyHostPort;
    }

    EmitLog(L"+ WireGuard userspace proxy started on " + proxyHostPort + L".");
    EmitVerbose(L"> wireproxy PID: " + std::to_wstring(pi.dwProcessId) +
                L"; config: " + g_wireProxyConfigPath);
    EmitVerbose(L"> wireproxy health endpoint: http://127.0.0.1:" +
                std::to_wstring(healthPort) + L"/metrics.");

    EmitLog(L"> Waiting for the WireGuard handshake...");
    bool handshake = false;
    std::wstring lastMetrics;
    int attempts = 0;
    const ULONGLONG handshakeStart = GetTickCount64();
    LOG_DEBUG(L"Handshake wait started for endpoint " + ConfigEndpoint(wgConfigText) + L".");
    for (int i = 0; i < 75; ++i) {
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            DWORD code = (DWORD)-1;
            GetExitCodeProcess(pi.hProcess, &code);
            EmitVerbose(L"! wireproxy exited during the handshake wait (code " +
                        std::to_wstring(code) + L").");
            wchar_t hex[16]{};
            swprintf_s(hex, L"%08lX", code);
            LOG_ERROR(L"wireproxy exited during startup: code=" +
                      std::to_wstring(code) + L" (0x" + hex + L"), runtime=" +
                      FormatDuration(GetTickCount64() - handshakeStart) +
                      L", config=" + g_wireProxyConfigPath + L".");
            for (const std::wstring& line : WireProxyOutputTail())
                LogAt(kLogError, L"StartWireGuardProxyOnce", line, false);
            break;
        }

        ++attempts;
        std::wstring metrics;
        if (FetchHttpText(L"127.0.0.1", (INTERNET_PORT)healthPort, L"/metrics",
                          false, nullptr, metrics)) {
            lastMetrics = metrics;
            bool handshakeNow = MetricsShowHandshake(metrics);
            const std::wstring txText = MetricValue(metrics, L"tx_bytes=");
            const std::wstring rxText = MetricValue(metrics, L"rx_bytes=");
            if (!txText.empty())
                g_lastTxBytes = _wcstoi64(txText.c_str(), nullptr, 10);
            if (!rxText.empty())
                g_lastRxBytes = _wcstoi64(rxText.c_str(), nullptr, 10);
            if (handshakeNow || i % 5 == 0) {
                EmitVerbose(L"> Handshake poll " + std::to_wstring(attempts) +
                            L"/75: tx=" + txText +
                            L" rx=" + rxText +
                            L" handshake=" + (handshakeNow ? L"yes" : L"no") + L".");
            }
            LOG_DEBUG(L"Handshake poll " + std::to_wstring(attempts) + L"/75: tx=" +
                      txText + L", rx=" + rxText + L", elapsed=" +
                      FormatDuration(GetTickCount64() - handshakeStart) +
                      L", endpoint=" + ConfigEndpoint(wgConfigText) + L".");
            if (handshakeNow) {
                handshake = true;
                break;
            }
        }
        else if (i % 5 == 0) {
            EmitVerbose(L"> Handshake poll " + std::to_wstring(attempts) +
                        L"/75: health endpoint not ready yet.");
        }
        Sleep(200);
    }

    if (!handshake) {
        EmitVerbose(L"! Handshake polling stopped after " +
                    std::to_wstring(attempts) + L" attempt(s).");
        std::wstring tx = MetricValue(lastMetrics, L"tx_bytes=");
        std::wstring rx = MetricValue(lastMetrics, L"rx_bytes=");
        if (!tx.empty() || !rx.empty())
            EmitLog(L"! Handshake traffic: sent " + (tx.empty() ? L"?" : tx) +
                    L" bytes, received " + (rx.empty() ? L"?" : rx) + L" bytes.");
        std::wstring endpoint = ConfigEndpoint(wgConfigText);
        if (!endpoint.empty())
            EmitLog(L"! No handshake reply from " + endpoint +
                    L". Check that the server is up and its UDP port is reachable.");
        else
            EmitLog(L"! The peer never replied. Check that the VPN server is up.");

        // Diagnostic snapshot: everything needed to tell a dead peer from a
        // local routing or process problem, without reproducing the run.
        LOG_ERROR(L"Handshake timeout diagnostic: attempts=" +
                  std::to_wstring(attempts) + L", elapsed=" +
                  FormatDuration(GetTickCount64() - handshakeStart) +
                  L", tx=" + (tx.empty() ? std::wstring(L"?") : tx) +
                  L", rx=" + (rx.empty() ? std::wstring(L"?") : rx) +
                  L", endpoint=" + (endpoint.empty() ? std::wstring(L"(none)") : endpoint) +
                  L", proxy_port=" + std::to_wstring(proxyPort) +
                  L", health_port=" + std::to_wstring(healthPort) +
                  L", wireproxy_pid=" + std::to_wstring(pi.dwProcessId) +
                  L", wireproxy_alive=" +
                  (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0 ? L"no" : L"yes") +
                  L", local_time=" + IsoTimestamp() + L".");
        for (const std::wstring& line : WireProxyOutputTail())
            LogAt(kLogError, L"StartWireGuardProxyOnce", line, false);

        error = L"wireproxy did not establish a WireGuard handshake.";
        StopWireGuardProxy();
        return false;
    }

    g_lastHandshakeTick = GetTickCount64();
    EmitLog(L"+ WireGuard handshake established.");
    EmitVerbose(L"> Handshake confirmed after " + std::to_wstring(attempts) +
                L" health poll(s).");
    LOG_DEBUG(L"Handshake confirmed: polls=" + std::to_wstring(attempts) +
              L", elapsed=" + FormatDuration(g_lastHandshakeTick - handshakeStart) +
              L", tx=" + std::to_wstring(g_lastTxBytes) +
              L", rx=" + std::to_wstring(g_lastRxBytes) + L".");
    return true;
}

// Starts the tunnel, and if the configured peer never answers on its IPv4
// Tailscale address, retries once over the peer's tailnet IPv6 address.
static bool StartWireGuardProxy(const std::wstring& wgConfigText,
                                std::wstring& proxyHostPort, std::wstring& error,
                                int fixedProxyPort = 0, int fixedHealthPort = 0)
{
    std::wstring configText = wgConfigText;
    if (StartWireGuardProxyOnce(configText, proxyHostPort, error,
                                fixedProxyPort, fixedHealthPort))
        return true;

    if (!RewriteEndpointToTailscaleIpv6(configText))
        return false;

    std::wstring endpoint = ConfigEndpoint(configText);
    EmitVerbose(L"> The first WireGuard attempt failed; retrying over the peer's "
                L"Tailscale IPv6 address.");
    EmitLog(L"> Retrying the handshake over the peer's Tailscale IPv6 address" +
            (endpoint.empty() ? std::wstring() : L": " + endpoint));
    return StartWireGuardProxyOnce(configText, proxyHostPort, error,
                                   fixedProxyPort, fixedHealthPort);
}

static bool FetchHttpText(const wchar_t* host, INTERNET_PORT port, const wchar_t* path,
                          bool secure, const wchar_t* proxy, std::wstring& body,
                          int timeoutMs)
{
    body.clear();

    HINTERNET session = nullptr;
    if (proxy && *proxy) {
        session = WinHttpOpen(L"OpenCodeLauncher/1.0",
                              WINHTTP_ACCESS_TYPE_NAMED_PROXY, proxy,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    }
    else {
        session = WinHttpOpen(L"OpenCodeLauncher/1.0",
                              WINHTTP_ACCESS_TYPE_NO_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session)
        return false;
    if (timeoutMs > 0)
        WinHttpSetTimeouts(session, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    else
        WinHttpSetTimeouts(session, 5000, 5000, 8000, 15000);

    HINTERNET connect = WinHttpConnect(session, host, port, 0);
    HINTERNET request = connect
        ? WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES,
                             secure ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;

    bool ok = false;
    if (request &&
        WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr))
    {
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                                WINHTTP_NO_HEADER_INDEX) && status == 200)
        {
            std::string data;
            for (;;) {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available) || available == 0)
                    break;
                DWORD want = available > 4096 ? 4096 : available;
                std::vector<char> buffer(want);
                DWORD read = 0;
                if (!WinHttpReadData(request, buffer.data(), want, &read) || read == 0)
                    break;
                data.append(buffer.data(), read);
                if (data.size() > 8192)
                    break;
            }
            if (!data.empty()) {
                body = BytesToWide(data);
                ok = true;
            }
        }
    }

    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

static bool LooksLikeIPv6(const std::wstring& value)
{
    if (value.size() < 2 || value.size() > 64 || value.find(L':') == std::wstring::npos)
        return false;
    for (wchar_t c : value) {
        if (!iswxdigit(c) && c != L':' && c != L'.' && c != L'%')
            return false;
    }
    return true;
}

static bool LooksLikeIPv4(const std::wstring& value)
{
    if (value.empty() || value.size() > 15)
        return false;
    int dots = 0;
    for (wchar_t c : value) {
        if (c == L'.')
            ++dots;
        else if (!iswdigit(c))
            return false;
    }
    IN_ADDR addr{};
    return dots == 3 && InetPtonW(AF_INET, value.c_str(), &addr) == 1;
}

static std::wstring JsonStringValue(const std::wstring& json, const wchar_t* key)
{
    std::wstring needle = L"\"" + std::wstring(key) + L"\"";
    size_t pos = json.find(needle);
    if (pos == std::wstring::npos)
        return L"";

    pos = json.find(L':', pos + needle.size());
    if (pos == std::wstring::npos)
        return L"";
    pos = json.find(L'"', pos + 1);
    if (pos == std::wstring::npos)
        return L"";

    size_t end = pos + 1;
    while (end < json.size()) {
        if (json[end] == L'"' && json[end - 1] != L'\\')
            break;
        ++end;
    }
    if (end >= json.size())
        return L"";

    std::wstring value = json.substr(pos + 1, end - pos - 1);
    std::wstring unescaped;
    unescaped.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == L'\\' && i + 1 < value.size()) {
            wchar_t next = value[++i];
            if (next == L'n') unescaped += L' ';
            else if (next == L't') unescaped += L' ';
            else unescaped += next;
        }
        else {
            unescaped += value[i];
        }
    }
    return unescaped;
}

// Asks ipinfo for the public IP currently in use (IPv4 or IPv6). It tries the
// active local proxy first (the address OpenCode really uses) and falls back to
// the native connection when the peer does not forward traffic.
static bool FetchPublicIpInfo(bool ipv4, std::wstring& text,
                              bool allowDirect = true)
{
    text.clear();

    std::wstring proxyHostPort;
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        proxyHostPort = g_routeProxy;
    }

    const wchar_t* host = ipv4 ? L"ipinfo.io" : L"v6.ipinfo.io";
    std::wstring body;
    bool fetched = false;
    if (!proxyHostPort.empty()) {
        EmitVerbose(L"> Public IP request: https://" + std::wstring(host) +
                    L"/json through proxy http://" + proxyHostPort + L".");
        fetched = FetchHttpText(host, 443, L"/json", true,
                                proxyHostPort.c_str(), body, 8000);
        if (!fetched)
            EmitVerbose(L"! Public IP request through the proxy failed; trying a direct request.");
    }
    else {
        EmitVerbose(L"> Public IP request: https://" + std::wstring(host) +
                    L"/json (direct).");
    }
    if (!fetched && allowDirect) {
        fetched = FetchHttpText(host, 443, L"/json", true,
                                nullptr, body, 8000);
    }
    if (!fetched) {
        EmitVerbose(allowDirect
                        ? L"! Public IP request failed."
                        : L"! Public IP request through the active proxy failed; "
                          L"the direct fallback is disabled for this route.");
        return false;
    }

    std::wstring ip = JsonStringValue(body, L"ip");
    if (ipv4 ? !LooksLikeIPv4(ip) : !LooksLikeIPv6(ip)) {
        EmitVerbose(L"! Public IP response did not contain a usable " +
                    std::wstring(ipv4 ? L"IPv4" : L"IPv6") + L" address.");
        return false;
    }

    text = ip;
    std::wstring city = JsonStringValue(body, L"city");
    std::wstring country = JsonStringValue(body, L"country");
    if (!city.empty() && !country.empty())
        text += L"  \u00B7  " + city + L", " + country;
    else if (!country.empty())
        text += L"  \u00B7  " + country;
    EmitVerbose(L"+ Public IP response: " + text + L".");
    return true;
}

// Bring-your-own-proxy can be either family; try IPv4 first, then IPv6. BYOP
// passes allowDirect=false: a relay that cannot reach the internet must fail
// the check instead of silently reporting the machine's own address.
static bool FetchPublicIpAuto(std::wstring& text, bool allowDirect = true)
{
    return FetchPublicIpInfo(true, text, allowDirect) ||
           FetchPublicIpInfo(false, text, allowDirect);
}

static void DisconnectWarp()
{
    std::wstring warp = DetectWarp();
    if (warp.empty()) {
        EmitVerbose(L"! Could not find warp-cli; skipping the WARP disconnect.");
        return;
    }

    EmitVerbose(L"> warp-cli: disconnect");
    DWORD code = (DWORD)-1;
    std::wstring out;
    RunWarpCli(warp, L"disconnect", &code, &out);
    EmitVerbose(code == 0 ? L"+ WARP disconnected."
                          : L"! WARP disconnect returned code " +
                                std::to_wstring(code) + L".");
}

// Checks the public address the app would see through the local proxy.
static bool VerifyProxyEgress(const std::wstring& proxyHostPort, bool ipv4,
                              std::wstring& ip, int attempts = 3)
{
    ip.clear();
    const wchar_t* host = ipv4 ? L"api.ipify.org" : L"api6.ipify.org";
    for (int i = 0; i < attempts; ++i) {
        const ULONGLONG started = GetTickCount64();
        EmitVerbose(L"> Proxy egress check " + std::to_wstring(i + 1) + L"/" +
                    std::to_wstring(attempts) + L": https://" +
                    std::wstring(host) + L"/ through http://" +
                    proxyHostPort + L".");
        std::wstring body;
        if (FetchHttpText(host, 443, L"/", true, proxyHostPort.c_str(), body, 6000)) {
            std::wstring value = TrimSpaces(body);
            size_t newline = value.find_first_of(L"\r\n");
            if (newline != std::wstring::npos)
                value = TrimSpaces(value.substr(0, newline));
            LOG_DEBUG(L"Egress attempt " + std::to_wstring(i + 1) +
                      L": url=https://" + host + L"/, proxy=" + proxyHostPort +
                      L", family=" + (ipv4 ? std::wstring(L"IPv4") : std::wstring(L"IPv6")) +
                      L", elapsed=" + FormatDuration(GetTickCount64() - started) +
                      L", bytes=" + std::to_wstring(body.size()) +
                      L", status=200, body=" + value + L".");
            if ((ipv4 && LooksLikeIPv4(value)) || (!ipv4 && LooksLikeIPv6(value))) {
                ip = value;
                EmitVerbose(L"+ Proxy egress verified: " + ip + L".");

                const std::wstring leakCheck = ReadIniString(L"general", L"leak_check");
                if (_wcsicmp(leakCheck.c_str(), L"true") == 0) {
                    std::wstring direct;
                    if (FetchHttpText(host, 443, L"/", true, nullptr, direct, 6000)) {
                        direct = TrimSpaces(direct);
                        size_t directNewline = direct.find_first_of(L"\r\n");
                        if (directNewline != std::wstring::npos)
                            direct = TrimSpaces(direct.substr(0, directNewline));
                        if (!direct.empty() && direct == ip)
                            LOG_ERROR(L"Egress leak: the direct address matches the "
                                      L"proxied address (" + ip + L").");
                        else
                            LOG_DEBUG(L"Egress leak check: direct=" +
                                      (direct.empty() ? std::wstring(L"(none)") : direct) +
                                      L", proxied=" + ip + L".");
                    }
                }
                else {
                    LOG_DEBUG(L"Egress leak check skipped (set [general] leak_check=true to enable).");
                }
                return true;
            }
            EmitVerbose(L"! Proxy egress check returned an unusable address: " + value);
            LOG_WARN(L"Egress mismatch: expected family " +
                     (ipv4 ? std::wstring(L"IPv4") : std::wstring(L"IPv6")) +
                     L", got \"" + value + L"\" after " +
                     FormatDuration(GetTickCount64() - started) + L".");
        }
        else {
            EmitVerbose(L"! Proxy egress check failed to get a response.");
            LOG_WARN(L"Egress attempt " + std::to_wstring(i + 1) +
                     L" failed after " + FormatDuration(GetTickCount64() - started) + L".");
        }
        if (i + 1 < attempts)
            Sleep(1000);
    }
    return false;
}

static bool SetupWireGuard(std::wstring& proxyHostPort, bool ipv4,
                           int fixedProxyPort = 0, int fixedHealthPort = 0)
{
    proxyHostPort.clear();

    std::wstring config = FindWireGuardConfig();
    if (config.empty()) {
        EmitLog(L"! No WireGuard config found; skipping WireGuard.");
        std::wstring dir = WireGuardConfigDir();
        EmitLog(L"  Add one or more .conf files to: " + dir);
        EmitLog(L"  (or set [wireguard] config in settings.ini / OPENCODE_WIREGUARD_CONFIG)");
        return false;
    }

    EmitLog(L"> Using WireGuard config: " + config);

    std::wstring raw;
    if (!ReadTextFile(config, raw)) {
        EmitLog(L"x Could not read the WireGuard config.");
        return false;
    }

    if (raw.find(L"PASTE_") != std::wstring::npos) {
        EmitLog(L"x The WireGuard config still contains placeholders.");
        EmitLog(L"  Edit " + config + L" and paste your whole VPN config.");
        return false;
    }

    // Pick the routed block first so uniqueness runs in one place. WireGuard
    // always rotates to a fresh address inside the block; when there is no
    // block wider than one address, the Address entries are used as written.
    const bool unique = true;
    WireGuardBlock block;
    WireGuardBlockSource blockSource = WireGuardBlockSource::None;
    bool sawRoutePrefix = false;
    const bool haveBlock = FindWireGuardBlockForConfig(config, ipv4, block,
                                                       &blockSource,
                                                       &sawRoutePrefix);
    const wchar_t* family = ipv4 ? L"IPv4" : L"IPv6";
    const wchar_t* unit = ipv4 ? L"IP" : L"/64";

    // Persist a freshly detected PostUp/PostDown (or directive) block. When
    // there is none, warn and leave a placeholder in settings.ini; never treat
    // the Interface Address as permission to rotate.
    if (haveBlock && (blockSource == WireGuardBlockSource::Directive ||
                      blockSource == WireGuardBlockSource::Route)) {
        PersistWireGuardBlock(config, block);
    }
    else if (!haveBlock) {
        WarnMissingWireGuardBlock(config, ipv4, block, sawRoutePrefix);
    }

    EmitVerbose(std::wstring(L"> WireGuard family: ") + family +
                L"; unique " + unit + L": " + (unique ? L"on" : L"off") +
                L"; config block: " +
                (haveBlock ? block.prefix : std::wstring(L"(none)")) +
                L" (" + std::wstring(WireGuardBlockSourceName(blockSource)) + L")" +
                L"; rotatable: " + (haveBlock && block.rotatable ? L"yes" : L"no"));

    std::wstring preferred;
    if (unique && haveBlock && block.rotatable) {
        EmitLog(std::wstring(L"> Unique ") + unit +
                L" per UTC day: on; generating inside " + block.prefix + L"...");
        if (!GenerateRandomizedAddress(block.prefix, ipv4, preferred)) {
            EmitLog(L"x Could not generate an address inside " + block.prefix);
            return false;
        }
    }
    else if (!unique) {
        EmitLog(std::wstring(L"> Unique ") + unit +
                L" per UTC day: off; using the config address as-is.");
    }
    else if (haveBlock && !block.rotatable) {
        EmitLog(std::wstring(L"! Unique ") + unit + L" needs a block larger than " +
                (ipv4 ? L"/32" : L"/64") + L"; using the config address as-is.");
    }
    else {
        EmitLog(std::wstring(L"! Address rotation skipped for ") + family +
                L"; using the config address as-is.");
    }

    std::wstring normalized;
    std::wstring error;
    std::wstring assignedAddress;
    bool modified = false;
    if (!NormalizeWireGuardConfig(raw, normalized, modified, error, ipv4,
                                  &assignedAddress,
                                  haveBlock ? block.prefix : L"", preferred)) {
        EmitLog(L"x " + error);
        return false;
    }
    EmitLog(modified
                ? (ipv4 ? L"+ WireGuard config normalised to IPv4 only."
                        : L"+ WireGuard config normalised to IPv6 only.")
                : (ipv4 ? L"+ WireGuard config is already IPv4 only."
                        : L"+ WireGuard config is already IPv6 only."));
    EmitVerbose(std::wstring(L"> Normalised config: ") +
                std::to_wstring(normalized.size()) + L" characters" +
                (modified ? L" (rewritten)" : L" (unchanged)") + L".");
    if (!assignedAddress.empty())
        EmitLog(L"+ Source address for this run: " + assignedAddress);

    if (!StartWireGuardProxy(normalized, proxyHostPort, error,
                             fixedProxyPort, fixedHealthPort)) {
        EmitLog(L"x " + error);
        return false;
    }

    // Handshake success already proves the tunnel. This egress check is a
    // warning only, because some peers intentionally route only some families.
    EmitLog(ipv4 ? L"> Checking IPv4 egress through the WireGuard proxy..."
                 : L"> Checking IPv6 egress through the WireGuard proxy...");
    std::wstring ip;
    if (VerifyProxyEgress(proxyHostPort, ipv4, ip, 2))
        EmitLog(ipv4 ? L"+ WireGuard IPv4 egress: " + ip
                     : L"+ WireGuard IPv6 egress: " + ip);
    else
        EmitLog(ipv4
            ? L"! Could not verify IPv4 egress (this WireGuard config may be IPv6-only); continuing."
            : L"! Could not verify IPv6 egress through the proxy; continuing with WireGuard.");

    return true;
}

