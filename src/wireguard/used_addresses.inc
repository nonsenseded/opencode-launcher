// ---------------------------------------------------------------------------
// Used-address tracking (WireGuard only, resets at 00:00 UTC)
// ---------------------------------------------------------------------------

static std::wstring Ipv6Slash64Key(const IN6_ADDR& address)
{
    IN6_ADDR masked = address;
    for (int i = 8; i < 16; ++i)
        masked.u.Byte[i] = 0;
    wchar_t text[64]{};
    if (!InetNtopW(AF_INET6, &masked, text, 64))
        return L"";
    return text;
}

// Reads the state file and keeps only today's (UTC) entries. `todayText` is the
// compacted file content that can be written back after appending a new block.
static void LoadUsedBlocksToday(const std::wstring& file, std::set<std::wstring>& used,
                                std::wstring& todayText)
{
    used.clear();
    todayText.clear();

    if (file.empty())
        return;

    std::wstring text;
    if (!ReadTextFile(file, text))
        return;

    std::wstring today = UtcDateString();
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        std::wstring line = TrimLine(text.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (!line.empty() && line.rfind(today, 0) == 0) {
            size_t last = line.find_last_of(L' ');
            if (last != std::wstring::npos) {
                std::wstring key = TrimSpaces(line.substr(last + 1));
                if (!key.empty()) {
                    used.insert(key);
                    todayText += line + L"\r\n";
                }
            }
        }
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
}

static void SaveUsedBlocksToday(const std::wstring& file, const std::wstring& text)
{
    if (file.empty() || text.empty())
        return;
    WriteTextFile(file, text);
}

static bool RandomizeIpv4Address(const std::wstring& blockPrefix, std::wstring& out)
{
    out.clear();

    IN_ADDR block{};
    int length = -1;
    if (!ParseIpv4Prefix(blockPrefix, block, length)) {
        EmitLog(L"x Invalid IPv4 block: " + blockPrefix);
        return false;
    }

    unsigned long base = ntohl(block.S_un.S_addr);
    unsigned long hostMask = length >= 32 ? 0 : (0xFFFFFFFFul >> length);
    unsigned long host = 0;
    if (hostMask != 0) {
        unsigned char randomBytes[4]{};
        if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, randomBytes, sizeof(randomBytes),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
            return false;
        host = ((unsigned long)randomBytes[0] << 24) |
               ((unsigned long)randomBytes[1] << 16) |
               ((unsigned long)randomBytes[2] << 8) |
               (unsigned long)randomBytes[3];
        host &= hostMask;
        // Avoid the network and broadcast addresses on ordinary subnets.
        if (hostMask > 1) {
            if (host == 0)
                host = 1;
            else if (host == hostMask)
                host = hostMask - 1;
        }
    }

    IN_ADDR result{};
    result.S_un.S_addr = htonl((base & ~hostMask) | host);
    wchar_t text[64]{};
    if (!InetNtopW(AF_INET, &result, text, 64))
        return false;

    out = text;
    out += L"/";
    out += std::to_wstring(length);
    return true;
}

// Generates a fresh address inside a routed block. IPv6 uniqueness is keyed by
// /64; IPv4 uniqueness is keyed by the complete address. Both sets reset at
// 00:00 UTC.
static bool GenerateRandomizedAddress(const std::wstring& blockPrefix,
                                      bool ipv4, std::wstring& out)
{
    out.clear();

    std::wstring base;
    int length = -1;
    if (ipv4) {
        IN_ADDR block{};
        if (!ParseIpv4Prefix(blockPrefix, block, length)) {
            EmitLog(L"x Invalid randomize prefix: " + blockPrefix);
            return false;
        }
        base = Ipv4PrefixText(block, length);
    }
    else {
        IN6_ADDR block{};
        if (!ParseIpv6Prefix(blockPrefix, block, length)) {
            EmitLog(L"x Invalid randomize prefix: " + blockPrefix);
            return false;
        }
        base = Ipv6PrefixText(block, length);
    }

    std::wstring file = BlockStateFile(ipv4);
    std::lock_guard<std::mutex> lock(g_blockMutex);
    std::set<std::wstring> used;
    std::wstring todayText;
    LoadUsedBlocksToday(file, used, todayText);

    std::wstring chosen;
    std::wstring chosenKey;
    bool reused = false;

    const int attempts = 96;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        std::wstring candidate;
        if (ipv4) {
            if (!RandomizeIpv4Address(base, candidate)) {
                EmitLog(L"x Could not randomise an address inside " + blockPrefix);
                return false;
            }
        }
        else if (!RandomizeIpv6Address(base, candidate, nullptr, length)) {
            EmitLog(L"x Could not randomise an address inside " + blockPrefix);
            return false;
        }

        std::wstring host = candidate;
        size_t slash = host.find(L'/');
        if (slash != std::wstring::npos)
            host.resize(slash);

        std::wstring key;
        if (ipv4) {
            IN_ADDR address{};
            if (InetPtonW(AF_INET, host.c_str(), &address) != 1) {
                EmitLog(L"x Generated an invalid IPv4 address: " + candidate);
                return false;
            }
            key = host;
        }
        else {
            IN6_ADDR address{};
            if (InetPtonW(AF_INET6, host.c_str(), &address) != 1) {
                EmitLog(L"x Generated an invalid IPv6 address: " + candidate);
                return false;
            }
            key = Ipv6Slash64Key(address);
        }

        if (used.find(key) == used.end()) {
            chosen = candidate;
            chosenKey = key;
            break;
        }

        if (attempt == attempts - 1) {
            // Every address in the block was used today. Reuse one rather than
            // failing the launch; the log makes this explicit.
            chosen = candidate;
            chosenKey = key;
            reused = true;
        }
    }

    if (chosen.empty()) {
        EmitLog(L"x Could not generate an address inside " + blockPrefix);
        return false;
    }

    if (!reused && used.find(chosenKey) == used.end()) {
        todayText += UtcDateString() + L" " + UtcTimeString() + L" " + chosenKey + L"\r\n";
        SaveUsedBlocksToday(file, todayText);
    }

    if (ipv4) {
        EmitLog(L"+ Generated IPv4 address: " + chosen);
        EmitLog(L"+ Unique IP: " + chosenKey +
                (reused ? L" (all addresses in this block used today; reusing one)"
                        : L" (new for today, UTC)"));
    }
    else {
        EmitLog(L"+ Generated IPv6 address: " + chosen);
        EmitLog(L"+ /64 block: " + chosenKey +
                (reused ? L" (all /64 blocks used today; reusing one)"
                        : L" (new for today, UTC)"));
    }

    out = chosen;
    return true;
}

// Rewrites a WireGuard config so only the selected family is carried:
//   - Interface Address entries and DNS servers of the other family are dropped,
//   - when a preferred address was generated for a routed block, it replaces
//     the config address inside that block and is placed first,
//   - AllowedIPs entries of the other family are dropped; the other family's
//     default route becomes the selected family's default,
//   - a peer without AllowedIPs gets the selected family's default route.
// When no preferred address is supplied the selected family's Address entries
// are kept exactly as written.
// The Endpoint may stay IPv4 (that is only the outer transport).
static bool NormalizeWireGuardConfig(const std::wstring& raw, std::wstring& out,
                                     bool& modified, std::wstring& error,
                                     bool ipv4,
                                     std::wstring* assignedAddress = nullptr,
                                     const std::wstring& randomizePrefix = L"",
                                     const std::wstring& preferredAddress = L"")
{
    out.clear();
    error.clear();
    modified = false;
    if (assignedAddress)
        assignedAddress->clear();

    const wchar_t* familyName = ipv4 ? L"IPv4" : L"IPv6";
    const wchar_t* defaultDns = ipv4 ? kDefaultWireGuardDns4 : kDefaultWireGuardDns;
    const wchar_t* defaultAllowed = ipv4 ? L"0.0.0.0/0" : L"::/0";

    auto itemIsIpv4 = [](const std::wstring& item) {
        return item.find(L':') == std::wstring::npos;
    };
    auto itemMatchesFamily = [&](const std::wstring& item) {
        return itemIsIpv4(item) == ipv4;
    };

    // Optional routed block. When present, only the block is randomised and
    // every other Interface Address is kept verbatim, so the transport address
    // that reaches the peer's gateway stays valid.
    IN6_ADDR randomizeBlock6{};
    IN_ADDR randomizeBlock4{};
    int randomizeLength = -1;
    bool haveRandomizeBlock = false;
    if (!randomizePrefix.empty()) {
        haveRandomizeBlock = ipv4
            ? ParseIpv4Prefix(randomizePrefix, randomizeBlock4, randomizeLength)
            : ParseIpv6Prefix(randomizePrefix, randomizeBlock6, randomizeLength);
        if (!haveRandomizeBlock && !preferredAddress.empty()) {
            error = std::wstring(L"The [wireguard] randomize setting is not an ") +
                    familyName + L" prefix: " + randomizePrefix;
            return false;
        }
    }

    auto itemInRandomizeBlock = [&](const std::wstring& item) {
        if (!haveRandomizeBlock)
            return false;
        std::wstring host = item;
        size_t slash = host.find(L'/');
        if (slash != std::wstring::npos)
            host.resize(slash);
        host = TrimSpaces(host);
        if (ipv4) {
            IN_ADDR address{};
            return InetPtonW(AF_INET, host.c_str(), &address) == 1 &&
                   Ipv4InPrefix(address, randomizeBlock4, randomizeLength);
        }
        IN6_ADDR address{};
        return InetPtonW(AF_INET6, host.c_str(), &address) == 1 &&
               Ipv6InPrefix(address, randomizeBlock6, randomizeLength);
    };

    std::vector<std::wstring> lines;
    size_t start = 0;
    for (;;) {
        size_t end = raw.find(L'\n', start);
        std::wstring line = raw.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start);
        lines.push_back(TrimLine(line));
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }

    enum Section { kNone, kInterface, kPeer };
    Section section = kNone;
    bool sawInterface = false;
    bool sawPeer = false;
    bool hasPrivateKey = false;
    bool hasAddress = false;
    bool peerHasAllowed = false;
    bool dnsSeen = false;

    auto finishInterface = [&]() {
        if (section == kInterface && !dnsSeen) {
            out += std::wstring(L"DNS = ") + defaultDns + L"\n";
            dnsSeen = true;
            modified = true;
        }
    };

    auto finishPeer = [&]() {
        if (section == kPeer && !peerHasAllowed) {
            out += std::wstring(L"AllowedIPs = ") + defaultAllowed + L"\n";
            modified = true;
            peerHasAllowed = true;
        }
    };

    for (const std::wstring& line : lines) {
        std::wstring trimmed = TrimSpaces(line);

        if (!trimmed.empty() && trimmed[0] == L'[') {
            finishInterface();
            finishPeer();
            if (EqualsIgnoreCase(trimmed, L"[Interface]")) {
                section = kInterface;
                sawInterface = true;
            }
            else if (EqualsIgnoreCase(trimmed, L"[Peer]")) {
                section = kPeer;
                sawPeer = true;
                peerHasAllowed = false;
            }
            else {
                section = kNone;
            }
            out += line + L"\n";
            continue;
        }

        if (trimmed.empty() || trimmed[0] == L'#' || trimmed[0] == L';') {
            out += line + L"\n";
            continue;
        }

        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) {
            out += line + L"\n";
            continue;
        }

        std::wstring key = TrimSpaces(line.substr(0, eq));
        std::wstring value = TrimSpaces(line.substr(eq + 1));

        if (section == kInterface && EqualsIgnoreCase(key, L"Address")) {
            std::vector<std::wstring> keep;
            std::wstring preferredEntry;

            // When a preferred address was generated for this launch, use it as
            // the routed-block address. It is always placed first so gVisor
            // (inside wireproxy) selects it as the outbound source.
            if (!preferredAddress.empty()) {
                if (haveRandomizeBlock && itemInRandomizeBlock(preferredAddress)) {
                    preferredEntry = preferredAddress;
                    if (preferredEntry.find(L'/') == std::wstring::npos)
                        preferredEntry += L"/" + std::to_wstring(randomizeLength);
                    modified = true;
                }
                else {
                    EmitLog(L"! Preferred address is outside the randomize block; using the config address.");
                }
            }

            for (const std::wstring& item : SplitList(value)) {
                if (!itemMatchesFamily(item)) {
                    modified = true;
                    continue;
                }

                if (!preferredEntry.empty() && itemInRandomizeBlock(item)) {
                    // Replaced by the generated/preferred address below.
                    modified = true;
                    continue;
                }
                keep.push_back(item);
            }

            if (!preferredEntry.empty()) {
                // The routed block address goes first: gVisor (inside
                // wireproxy) uses the first primary address for new outbound
                // connections when no source is given.
                keep.insert(keep.begin(), preferredEntry);
            }

            if (keep.empty()) {
                error = std::wstring(L"WireGuard config has no ") + familyName +
                        L" Interface Address. Add an " + familyName +
                        (ipv4 ? L" address (for example 10.0.0.2/32)."
                              : L" address (for example fd00::2/128).");
                return false;
            }
            hasAddress = true;
            if (assignedAddress && assignedAddress->empty())
                *assignedAddress = keep.front();
            out += L"Address = " + JoinList(keep) + L"\n";
            continue;
        }

        if (section == kInterface && EqualsIgnoreCase(key, L"DNS")) {
            std::vector<std::wstring> keep;
            for (const std::wstring& item : SplitList(value)) {
                if (itemMatchesFamily(item))
                    keep.push_back(item);
                else
                    modified = true;
            }
            if (keep.empty()) {
                // Do not leave a dangling "DNS =" line behind.
                modified = true;
                continue;
            }
            out += L"DNS = " + JoinList(keep) + L"\n";
            dnsSeen = true;
            continue;
        }

        if (section == kInterface && EqualsIgnoreCase(key, L"PrivateKey") && !value.empty())
            hasPrivateKey = true;

        if (section == kPeer && EqualsIgnoreCase(key, L"AllowedIPs")) {
            std::vector<std::wstring> keep;
            bool hadOtherDefault = false;
            bool hasFamilyDefault = false;
            for (const std::wstring& item : SplitList(value)) {
                if (itemMatchesFamily(item)) {
                    keep.push_back(item);
                    if (item == defaultAllowed)
                        hasFamilyDefault = true;
                }
                else {
                    modified = true;
                    if (item == (ipv4 ? L"::/0" : L"0.0.0.0/0"))
                        hadOtherDefault = true;
                }
            }
            if (keep.empty()) {
                keep.push_back(defaultAllowed);
                hasFamilyDefault = true;
                modified = true;
            }
            if (hadOtherDefault && !hasFamilyDefault) {
                keep.insert(keep.begin(), defaultAllowed);
                modified = true;
            }
            out += L"AllowedIPs = " + JoinList(keep) + L"\n";
            peerHasAllowed = true;
            continue;
        }

        out += line + L"\n";
    }

    finishInterface();
    finishPeer();

    if (!sawInterface) {
        error = L"WireGuard config is missing an [Interface] section.";
        return false;
    }
    if (!sawPeer) {
        error = L"WireGuard config is missing a [Peer] section.";
        return false;
    }
    if (!hasPrivateKey) {
        error = L"WireGuard config is missing the Interface PrivateKey.";
        return false;
    }
    if (!hasAddress) {
        error = std::wstring(L"WireGuard config has no ") + familyName +
                L" Interface Address.";
        return false;
    }
    return true;
}

static int FindFreeTcpPort()
{
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET)
        return 0;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;

    int port = 0;
    if (bind(sock, (sockaddr*)&address, sizeof(address)) == 0) {
        sockaddr_in bound{};
        int length = sizeof(bound);
        if (getsockname(sock, (sockaddr*)&bound, &length) == 0)
            port = ntohs(bound.sin_port);
    }
    closesocket(sock);
    return port;
}

static std::wstring WireGuardConfigDir()
{
    std::wstring dir = ExeDirectory();
    if (dir.empty())
        return L"";
    return dir + L"\\wireguard";
}

static bool IsConfFileName(const std::wstring& name)
{
    return name.size() > 5 &&
           _wcsicmp(name.c_str() + name.size() - 5, L".conf") == 0;
}

static bool IsAbsolutePath(const std::wstring& path)
{
    if (path.size() >= 2 && path[1] == L':')
        return true;
    return path.size() >= 2 &&
           (path[0] == L'\\' || path[0] == L'/') &&
           (path[1] == L'\\' || path[1] == L'/');
}

static std::wstring BaseName(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

static bool WireGuardConfigHasPlaceholder(const std::wstring& path)
{
    std::wstring raw;
    if (!ReadTextFile(path, raw))
        return false;   // let SetupWireGuard report the read error
    return raw.find(L"PASTE_") != std::wstring::npos;
}

// Folder configs are the primary source. When the folder has no .conf files,
// the old single-file locations are used so existing installs keep working.
static std::vector<WireGuardConfigEntry> ListWireGuardConfigs()
{
    std::vector<WireGuardConfigEntry> entries;

    std::wstring dir = WireGuardConfigDir();
    if (!dir.empty()) {
        std::wstring pattern = dir + L"\\*.conf";
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    continue;
                std::wstring name = fd.cFileName;
                if (!IsConfFileName(name))
                    continue;
                WireGuardConfigEntry entry;
                entry.name = name;
                entry.path = dir + L"\\" + name;
                entry.usable = !WireGuardConfigHasPlaceholder(entry.path);
                entries.push_back(entry);
            } while (FindNextFileW(find, &fd));
            FindClose(find);
        }
    }

    if (entries.empty() && !g_wireGuardConfig.empty() &&
        FileExists(g_wireGuardConfig)) {
        WireGuardConfigEntry entry;
        entry.name = BaseName(g_wireGuardConfig);
        entry.path = g_wireGuardConfig;
        entry.usable = !WireGuardConfigHasPlaceholder(entry.path);
        entries.push_back(entry);
    }

    if (entries.empty()) {
        std::wstring exeDir = ExeDirectory();
        std::wstring candidates[] = {
            exeDir + L"\\wireguard.conf",
            exeDir + L"\\wg.conf",
            L"wireguard.conf"
        };
        for (const std::wstring& candidate : candidates) {
            if (!FileExists(candidate))
                continue;
            WireGuardConfigEntry entry;
            entry.name = BaseName(candidate);
            entry.path = candidate;
            entry.usable = !WireGuardConfigHasPlaceholder(entry.path);
            entries.push_back(entry);
            break;
        }
    }

    std::sort(entries.begin(), entries.end(),
              [](const WireGuardConfigEntry& a, const WireGuardConfigEntry& b) {
                  return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
              });
    return entries;
}

static size_t RandomIndex(size_t count)
{
    if (count <= 1)
        return 0;
    std::random_device rd;
    std::uniform_int_distribution<size_t> dist(0, count - 1);
    return dist(rd);
}

static bool WireGuardConfigIsRandom()
{
    std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
    return g_wireGuardSelection.empty() ||
           _wcsicmp(g_wireGuardSelection.c_str(), L"random") == 0;
}

static std::wstring WireGuardSelectionLabel()
{
    std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
    if (g_wireGuardSelection.empty() ||
        _wcsicmp(g_wireGuardSelection.c_str(), L"random") == 0)
        return L"random";
    return g_wireGuardSelection;
}

static std::wstring ResolveWireGuardConfig(bool advance)
{
    // Explicit environment override wins, useful for testing one file.
    std::wstring fromEnv = GetEnv(L"OPENCODE_WIREGUARD_CONFIG");
    if (!fromEnv.empty() && FileExists(fromEnv))
        return fromEnv;

    // An absolute [wireguard] config path is an intentional override.
    if (!g_wireGuardConfig.empty() && IsAbsolutePath(g_wireGuardConfig) &&
        FileExists(g_wireGuardConfig))
        return g_wireGuardConfig;

    std::vector<WireGuardConfigEntry> entries = ListWireGuardConfigs();
    if (entries.empty())
        return L"";

    std::wstring selection;
    std::wstring current;
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        selection = g_wireGuardSelection;
        current = g_wireGuardActiveConfig;
    }

    bool random = selection.empty() ||
                  _wcsicmp(selection.c_str(), L"random") == 0;
    if (!random) {
        for (const WireGuardConfigEntry& entry : entries) {
            if (_wcsicmp(entry.name.c_str(), selection.c_str()) == 0)
                return entry.path;
        }
        EmitLog(L"! WireGuard config not found: " + selection +
                L"; picking one from the folder instead.");
    }

    std::vector<const WireGuardConfigEntry*> candidates;
    for (const WireGuardConfigEntry& entry : entries) {
        if (entry.usable)
            candidates.push_back(&entry);
    }
    if (candidates.empty()) {
        for (const WireGuardConfigEntry& entry : entries)
            candidates.push_back(&entry);
    }

    if (candidates.size() == 1)
        return candidates.front()->path;

    // Prefer a different config on Change IP / a fresh Start.
    std::vector<const WireGuardConfigEntry*> pool;
    for (const WireGuardConfigEntry* entry : candidates) {
        if (advance && candidates.size() > 1 && !current.empty() &&
            _wcsicmp(entry->path.c_str(), current.c_str()) == 0)
            continue;
        pool.push_back(entry);
    }
    if (pool.empty())
        pool = candidates;

    return pool[RandomIndex(pool.size())]->path;
}

static std::wstring SelectWireGuardConfigForRun()
{
    std::wstring picked = ResolveWireGuardConfig(true);
    if (!picked.empty()) {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        g_wireGuardActiveConfig = picked;
    }
    return picked;
}

static std::wstring FindWireGuardConfig()
{
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        if (!g_wireGuardActiveConfig.empty() &&
            FileExists(g_wireGuardActiveConfig))
            return g_wireGuardActiveConfig;
    }

    std::wstring picked = ResolveWireGuardConfig(false);
    if (!picked.empty()) {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        g_wireGuardActiveConfig = picked;
    }
    return picked;
}

// True when Change IP can switch to a different config file as well as re-roll
// the address. Only random mode with more than one usable config does that.
static bool WireGuardConfigRotationAvailable()
{
    if (!WireGuardConfigIsRandom())
        return false;
    std::wstring fromEnv = GetEnv(L"OPENCODE_WIREGUARD_CONFIG");
    if (!fromEnv.empty() && FileExists(fromEnv))
        return false;
    if (!g_wireGuardConfig.empty() && IsAbsolutePath(g_wireGuardConfig) &&
        FileExists(g_wireGuardConfig))
        return false;

    int usable = 0;
    for (const WireGuardConfigEntry& entry : ListWireGuardConfigs()) {
        if (entry.usable)
            ++usable;
    }
    return usable > 1;
}

// The routed block used for uniqueness. IPv6 rotates /64 sub-blocks inside a
// prefix wider than /64; IPv4 rotates complete addresses inside a subnet wider
// than /32.
//
// PostUp/PostDown is the primary automatic source because providers usually
// include their routed prefix in a route command. An Interface Address is only
// a hint: it proves which address the peer assigned, not which prefix the
// provider actually routes. The launcher therefore never rotates on an Address
// alone; a missing route block produces a warning and a settings.ini
// placeholder instead.
enum class WireGuardBlockSource
{
    None,
    Directive,
    Route,
    Stored,
    Setting,
    AddressHint
};

struct WireGuardBlock
{
    bool ipv4 = false;
    bool valid = false;
    bool rotatable = false;
    int length = 0;
    std::wstring prefix;
    WireGuardBlockSource source = WireGuardBlockSource::None;
};

static const wchar_t* WireGuardBlockSourceName(WireGuardBlockSource source)
{
    switch (source) {
    case WireGuardBlockSource::Directive:   return L"config directive";
    case WireGuardBlockSource::Route:       return L"PostUp/PostDown";
    case WireGuardBlockSource::Stored:      return L"saved settings.ini block";
    case WireGuardBlockSource::Setting:     return L"[wireguard] randomize";
    case WireGuardBlockSource::AddressHint: return L"Interface Address (hint only)";
    default:                                return L"none";
    }
}

static bool ParseWireGuardBlock(const std::wstring& text, bool ipv4,
                                WireGuardBlock& block)
{
    block = WireGuardBlock{};
    block.ipv4 = ipv4;
    if (ipv4) {
        IN_ADDR address{};
        int length = -1;
        if (!ParseIpv4Prefix(text, address, length))
            return false;
        const unsigned long host = ntohl(address.S_un.S_addr);
        const unsigned int firstOctet = (unsigned int)(host >> 24);
        // Default, loopback, link-local and multicast routes are not pools the
        // provider routes to this peer. Very broad routes are equally unsafe.
        if (length < 8 || firstOctet == 0 || firstOctet == 127 ||
            firstOctet >= 224 ||
            (host & 0xFFFF0000ul) == 0xA9FE0000ul)
            return false;
        block.prefix = Ipv4PrefixText(address, length);
        block.length = length;
        block.rotatable = length < 32;
    }
    else {
        IN6_ADDR address{};
        int length = -1;
        if (!ParseIpv6Prefix(text, address, length))
            return false;
        const unsigned char* bytes = address.u.Byte;
        bool allZero = true;
        for (int i = 0; i < 16; ++i) {
            if (bytes[i] != 0) {
                allZero = false;
                break;
            }
        }
        // Reject default/very broad routes, multicast and link-local prefixes.
        if (length < 16 || allZero || bytes[0] == 0xFF ||
            (bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0x80))
            return false;
        block.prefix = Ipv6PrefixText(address, length);
        block.length = length;
        block.rotatable = length < 64;
    }
    block.valid = !block.prefix.empty();
    return block.valid;
}

struct WireGuardConfigBlocks
{
    std::vector<WireGuardBlock> directives;
    std::vector<WireGuardBlock> routes;
    std::vector<WireGuardBlock> addressHints;
    std::vector<IN6_ADDR> addresses6;
    std::vector<IN_ADDR> addresses4;
};

static bool ParseWireGuardBlockDirective(const std::wstring& trimmed, bool ipv4,
                                         WireGuardBlock& block)
{
    if (trimmed.empty() || (trimmed[0] != L'#' && trimmed[0] != L';'))
        return false;

    std::wstring body = TrimSpaces(trimmed.substr(1));
    size_t sep = body.find_first_of(L"=:");
    if (sep == std::wstring::npos)
        return false;

    std::wstring key = TrimSpaces(body.substr(0, sep));
    if (!EqualsIgnoreCase(key, L"opencode-block") &&
        !EqualsIgnoreCase(key, L"opencode-pool") &&
        !EqualsIgnoreCase(key, L"routed-block") &&
        !EqualsIgnoreCase(key, L"wireguard-block"))
        return false;

    std::wstring value = TrimSpaces(body.substr(sep + 1));
    if (!ParseWireGuardBlock(value, ipv4, block))
        return false;

    block.source = WireGuardBlockSource::Directive;
    return true;
}

static void AddUniqueWireGuardBlock(std::vector<WireGuardBlock>& blocks,
                                    const WireGuardBlock& block)
{
    for (const WireGuardBlock& existing : blocks) {
        if (_wcsicmp(existing.prefix.c_str(), block.prefix.c_str()) == 0)
            return;
    }
    blocks.push_back(block);
}

static bool ContainsIgnoreCase(const std::wstring& text, const wchar_t* needle)
{
    if (needle == nullptr || *needle == L'\0')
        return false;
    const size_t length = wcslen(needle);
    if (text.size() < length)
        return false;
    for (size_t i = 0; i + length <= text.size(); ++i) {
        if (_wcsnicmp(text.c_str() + i, needle, length) == 0)
            return true;
    }
    return false;
}

static void AddWireGuardAddress(WireGuardConfigBlocks& parsed,
                                const std::wstring& item, bool ipv4)
{
    std::wstring host = item;
    size_t slash = host.find(L'/');
    if (slash != std::wstring::npos)
        host.resize(slash);
    host = TrimSpaces(host);

    if (ipv4) {
        IN_ADDR address{};
        if (InetPtonW(AF_INET, host.c_str(), &address) == 1)
            parsed.addresses4.push_back(address);
    }
    else {
        IN6_ADDR address{};
        if (InetPtonW(AF_INET6, host.c_str(), &address) == 1)
            parsed.addresses6.push_back(address);
    }

    WireGuardBlock hint;
    if (ParseWireGuardBlock(item, ipv4, hint))
        AddUniqueWireGuardBlock(parsed.addressHints, hint);
}

static WireGuardConfigBlocks ReadWireGuardConfigBlocks(const std::wstring& raw,
                                                       bool ipv4)
{
    WireGuardConfigBlocks parsed;
    bool inInterface = false;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = raw.find(L'\n', start);
        std::wstring line = TrimLine(raw.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start));
        std::wstring trimmed = TrimSpaces(line);

        // Explicit directive, anywhere in the file:
        //   # opencode-block = 2001:db8::/32
        // This is the authoritative override when a provider uses a route
        // command the generic parser does not understand.
        WireGuardBlock directive;
        if (ParseWireGuardBlockDirective(trimmed, ipv4, directive))
            AddUniqueWireGuardBlock(parsed.directives, directive);

        if (!trimmed.empty() && trimmed[0] == L'[') {
            inInterface = EqualsIgnoreCase(trimmed, L"[Interface]");
        }
        else if (inInterface && !trimmed.empty() &&
                 trimmed[0] != L'#' && trimmed[0] != L';') {
            size_t eq = trimmed.find(L'=');
            if (eq != std::wstring::npos) {
                std::wstring key = TrimSpaces(trimmed.substr(0, eq));
                std::wstring value = TrimSpaces(trimmed.substr(eq + 1));

                if (EqualsIgnoreCase(key, L"Address")) {
                    for (const std::wstring& item : SplitList(value))
                        AddWireGuardAddress(parsed, item, ipv4);
                }
                else if (EqualsIgnoreCase(key, L"PostUp") ||
                         EqualsIgnoreCase(key, L"PostDown")) {
                    // Providers usually advertise the routed pool in a route
                    // command, for example:
                    //   ip -6 route add unreachable 2001:db8::/32
                    // Split multi-command lines and only inspect route
                    // commands, so "ip addr change ..." and iptables rules are
                    // not mistaken for a routed pool.
                    size_t commandStart = 0;
                    while (commandStart <= value.size()) {
                        size_t commandEnd = value.find(L';', commandStart);
                        std::wstring command = value.substr(
                            commandStart,
                            commandEnd == std::wstring::npos
                                ? std::wstring::npos
                                : commandEnd - commandStart);
                        commandStart = commandEnd == std::wstring::npos
                                           ? value.size() + 1
                                           : commandEnd + 1;

                        if (!ContainsIgnoreCase(command, L"route") ||
                            (!ContainsIgnoreCase(command, L"add") &&
                             !ContainsIgnoreCase(command, L"replace") &&
                             !ContainsIgnoreCase(command, L"del") &&
                             !ContainsIgnoreCase(command, L"delete") &&
                             !ContainsIgnoreCase(command, L"change")))
                            continue;

                        // Only prefixes are considered; bare gateways and
                        // device names are ignored. The caller later checks
                        // that the prefix contains an Interface Address.
                        size_t pos = 0;
                        while (pos < command.size()) {
                            while (pos < command.size() &&
                                   (iswspace(command[pos]) ||
                                    command[pos] == L','))
                                ++pos;
                            size_t tokenStart = pos;
                            while (pos < command.size() &&
                                   !iswspace(command[pos]) &&
                                   command[pos] != L',')
                                ++pos;
                            if (pos > tokenStart) {
                                std::wstring token = command.substr(
                                    tokenStart, pos - tokenStart);
                                // Strip shell punctuation around the token.
                                while (!token.empty() &&
                                       (token.front() == L'"' ||
                                        token.front() == L'\'' ||
                                        token.front() == L'(' ||
                                        token.front() == L'['))
                                    token.erase(token.begin());
                                while (!token.empty() &&
                                       (token.back() == L'"' ||
                                        token.back() == L'\'' ||
                                        token.back() == L')' ||
                                        token.back() == L']'))
                                    token.pop_back();

                                if (token.find(L'/') != std::wstring::npos) {
                                    WireGuardBlock block;
                                    if (ParseWireGuardBlock(token, ipv4, block)) {
                                        block.source =
                                            WireGuardBlockSource::Route;
                                        AddUniqueWireGuardBlock(parsed.routes,
                                                                block);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
    return parsed;
}

// True when a route prefix contains one of the config's Interface Addresses.
// This rejects default routes, split-tunnel routes and unrelated networks that
// happen to appear in PostUp/PostDown.
static bool WireGuardBlockContainsAddress(const WireGuardBlock& block,
                                          const WireGuardConfigBlocks& parsed)
{
    if (block.ipv4) {
        IN_ADDR prefix{};
        int length = -1;
        if (!ParseIpv4Prefix(block.prefix, prefix, length))
            return false;
        for (const IN_ADDR& address : parsed.addresses4) {
            if (Ipv4InPrefix(address, prefix, length))
                return true;
        }
    }
    else {
        IN6_ADDR prefix{};
        int length = -1;
        if (!ParseIpv6Prefix(block.prefix, prefix, length))
            return false;
        for (const IN6_ADDR& address : parsed.addresses6) {
            if (Ipv6InPrefix(address, prefix, length))
                return true;
        }
    }
    return false;
}

// The widest route prefix that still contains a peer address is the pool the
// provider advertises (a /56 wins over a /128 host route).
static bool PickBestRouteBlock(const WireGuardConfigBlocks& parsed,
                               WireGuardBlock& block)
{
    bool have = false;
    for (const WireGuardBlock& candidate : parsed.routes) {
        if (!WireGuardBlockContainsAddress(candidate, parsed))
            continue;
        if (!have || candidate.length < block.length) {
            block = candidate;
            have = true;
        }
    }
    return have;
}

static bool PickWidestBlock(const std::vector<WireGuardBlock>& blocks,
                            WireGuardBlock& block)
{
    bool have = false;
    for (const WireGuardBlock& candidate : blocks) {
        if (!have || candidate.length < block.length) {
            block = candidate;
            have = true;
        }
    }
    return have;
}

// Some providers (UnioHost) advertise the routed pool in a comment instead of
// a PostUp route, for example:
//   #   IPv6 : 2001:db8::/32 (the whole block is yours)
// Only comment lines that mention a provider/block keyword are inspected, and
// only rotatable prefixes are accepted, so example addresses elsewhere in the
// file are ignored. This is used by the importer; normal startup still relies
// on PostUp/PostDown, explicit directives and saved blocks.
static bool FindProviderBlockInComments(const std::wstring& raw, bool ipv4,
                                        WireGuardBlock& block)
{
    block = WireGuardBlock{};
    std::vector<WireGuardBlock> found;

    static const wchar_t* keywords[] = {
        L"ipv6", L"ipv4", L"uniohost", L"route64", L"routed",
        L"subnet", L"block", L"pool", L"prefix", L"adresses"
    };

    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = raw.find(L'\n', start);
        std::wstring line = TrimLine(raw.substr(
            start, end == std::wstring::npos ? std::wstring::npos
                                             : end - start));
        start = end == std::wstring::npos ? raw.size() + 1 : end + 1;

        std::wstring trimmed = TrimSpaces(line);
        if (trimmed.empty() || (trimmed[0] != L'#' && trimmed[0] != L';'))
            continue;

        bool candidateLine = false;
        for (const wchar_t* keyword : keywords) {
            if (ContainsIgnoreCase(trimmed, keyword)) {
                candidateLine = true;
                break;
            }
        }
        if (!candidateLine)
            continue;

        // Pull "address/prefix" tokens out of the comment. Expanding around
        // each slash avoids punctuation and Markdown around the prefix.
        size_t pos = 0;
        while (pos < trimmed.size()) {
            size_t slash = trimmed.find(L'/', pos);
            if (slash == std::wstring::npos)
                break;
            pos = slash + 1;

            size_t left = slash;
            while (left > 0 &&
                   (iswxdigit(trimmed[left - 1]) || trimmed[left - 1] == L':' ||
                    trimmed[left - 1] == L'.'))
                --left;

            size_t right = slash + 1;
            while (right < trimmed.size() && iswdigit(trimmed[right]))
                ++right;
            if (right == slash + 1)
                continue;

            std::wstring token = trimmed.substr(left, right - left);
            WireGuardBlock candidate;
            if (ParseWireGuardBlock(token, ipv4, candidate) &&
                candidate.rotatable) {
                AddUniqueWireGuardBlock(found, candidate);
            }
        }
    }

    if (found.empty())
        return false;

    block = found.front();
    for (const WireGuardBlock& candidate : found) {
        if (candidate.length < block.length)
            block = candidate;
    }
    return true;
}

// Broad fallback for the importer: some providers print the routed block in a
// bare comment, a route command outside PostUp/PostDown, or another part of the
// file without one of the keywords above. Scan every line for a rotatable
// prefix. Default routes (/0, ::/1, 8000::/1) and Interface Addresses (/64 or
// /128) are rejected by ParseWireGuardBlock, so this only finds real pools.
static bool FindRotatableBlockAnywhere(const std::wstring& raw, bool ipv4,
                                       WireGuardBlock& block)
{
    block = WireGuardBlock{};
    std::vector<WireGuardBlock> found;

    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = raw.find(L'\n', start);
        std::wstring line = TrimLine(raw.substr(
            start, end == std::wstring::npos ? std::wstring::npos
                                             : end - start));
        start = end == std::wstring::npos ? raw.size() + 1 : end + 1;

        std::wstring trimmed = TrimSpaces(line);
        bool scanLine = !trimmed.empty() &&
                        (trimmed[0] == L'#' || trimmed[0] == L';');
        if (!scanLine) {
            size_t eq = trimmed.find(L'=');
            if (eq == std::wstring::npos) {
                // A bare line such as a pasted block.
                scanLine = true;
            }
            else {
                std::wstring key = TrimSpaces(trimmed.substr(0, eq));
                // PostUp/PostDown can carry the routed prefix. Other known
                // WireGuard keys (Address, AllowedIPs, DNS, keys, Endpoint)
                // are not provider pools and are skipped.
                scanLine =
                    EqualsIgnoreCase(key, L"PostUp") ||
                    EqualsIgnoreCase(key, L"PostDown") ||
                    EqualsIgnoreCase(key, L"PreUp") ||
                    EqualsIgnoreCase(key, L"PreDown") ||
                    (!EqualsIgnoreCase(key, L"AllowedIPs") &&
                     !EqualsIgnoreCase(key, L"DNS") &&
                     !EqualsIgnoreCase(key, L"Endpoint") &&
                     !EqualsIgnoreCase(key, L"PrivateKey") &&
                     !EqualsIgnoreCase(key, L"PublicKey") &&
                     !EqualsIgnoreCase(key, L"PresharedKey") &&
                     !EqualsIgnoreCase(key, L"PersistentKeepalive") &&
                     !EqualsIgnoreCase(key, L"MTU") &&
                     !EqualsIgnoreCase(key, L"ListenPort") &&
                     !EqualsIgnoreCase(key, L"FwMark") &&
                     !EqualsIgnoreCase(key, L"Table") &&
                     !EqualsIgnoreCase(key, L"SaveConfig"));
            }
        }
        if (!scanLine)
            continue;

        size_t pos = 0;
        while (pos < line.size()) {
            size_t slash = line.find(L'/', pos);
            if (slash == std::wstring::npos)
                break;
            pos = slash + 1;

            size_t left = slash;
            while (left > 0 &&
                   (iswxdigit(line[left - 1]) || line[left - 1] == L':' ||
                    line[left - 1] == L'.'))
                --left;

            size_t right = slash + 1;
            while (right < line.size() && iswdigit(line[right]))
                ++right;
            if (right == slash + 1)
                continue;

            std::wstring token = line.substr(left, right - left);
            WireGuardBlock candidate;
            if (ParseWireGuardBlock(token, ipv4, candidate) &&
                candidate.rotatable) {
                AddUniqueWireGuardBlock(found, candidate);
            }
        }
    }

    if (found.empty())
        return false;

    // Prefer a prefix that actually contains one of the config's Interface
    // Addresses. Route64-style blocks are outside the /64 Address, so fall back
    // to the widest rotatable prefix in the file.
    WireGuardConfigBlocks parsed = ReadWireGuardConfigBlocks(raw, ipv4);
    bool haveContained = false;
    WireGuardBlock contained;
    for (const WireGuardBlock& candidate : found) {
        if (!WireGuardBlockContainsAddress(candidate, parsed))
            continue;
        if (!haveContained || candidate.length < contained.length) {
            contained = candidate;
            haveContained = true;
        }
    }
    if (haveContained) {
        block = contained;
        return true;
    }

    block = found.front();
    for (const WireGuardBlock& candidate : found) {
        if (candidate.length < block.length)
            block = candidate;
    }
    return true;
}

