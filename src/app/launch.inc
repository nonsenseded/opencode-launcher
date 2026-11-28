// ---------------------------------------------------------------------------
// Launching OpenCode
// ---------------------------------------------------------------------------

struct CaseInsensitiveLess
{
    bool operator()(const std::wstring& a, const std::wstring& b) const
    {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    }
};

// Every route is a local egress proxy, so hosts on the machine's own LAN (an
// MCP server on a VM, a NAS, a dev box) must skip it. Clients match NO_PROXY
// entries by host name only: undici ignores "10.1.1.0/24", "10.1.1.*" and the
// network address, so each local subnet is expanded into concrete hosts.
// Adapters wider than /24 are narrowed to the /24 that contains the address,
// which keeps the environment block small and still covers a whole LAN.
static std::wstring Ipv4ToString(ULONG address)
{
    wchar_t text[16]{};
    swprintf_s(text, L"%u.%u.%u.%u",
               (address >> 24) & 0xFF, (address >> 16) & 0xFF,
               (address >> 8) & 0xFF, address & 0xFF);
    return text;
}

static std::vector<std::wstring> DetectLocalSubnetHosts()
{
    constexpr size_t kMaxHosts = 1024;
    std::vector<std::wstring> hosts;
    std::set<ULONG> seen;

    ULONG size = 16 * 1024;
    std::vector<BYTE> buffer(size);
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                        GAA_FLAG_SKIP_DNS_SERVER;
    ULONG rc = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                    (IP_ADAPTER_ADDRESSES*)buffer.data(), &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        rc = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                  (IP_ADAPTER_ADDRESSES*)buffer.data(), &size);
    }
    if (rc != NO_ERROR)
        return hosts;

    auto collect = [&](bool withGateway) {
        for (IP_ADAPTER_ADDRESSES* adapter =
                 (IP_ADAPTER_ADDRESSES*)buffer.data();
             adapter && hosts.size() < kMaxHosts; adapter = adapter->Next) {
            if (adapter->OperStatus != IfOperStatusUp)
                continue;
            // First pass covers adapters that carry a route; the second covers
            // the rest (VM host-only nets, VPNs) with whatever room is left, so
            // a machine with many virtual adapters never loses its real LAN.
            bool hasGateway = adapter->FirstGatewayAddress != nullptr;
            if (hasGateway != withGateway)
                continue;

            for (IP_ADAPTER_UNICAST_ADDRESS* unicast =
                     adapter->FirstUnicastAddress;
                 unicast && hosts.size() < kMaxHosts; unicast = unicast->Next) {
                if (!unicast->Address.lpSockaddr ||
                    unicast->Address.lpSockaddr->sa_family != AF_INET)
                    continue;

                auto* sin = (sockaddr_in*)unicast->Address.lpSockaddr;
                ULONG address = ntohl(sin->sin_addr.S_un.S_addr);
                unsigned first = (address >> 24) & 0xFF;
                // Loopback and APIPA (169.254/16) are never useful here.
                if (first == 127 ||
                    (first == 169 && ((address >> 16) & 0xFF) == 254))
                    continue;

                unsigned prefix = unicast->OnLinkPrefixLength;
                if (prefix == 0 || prefix > 32)
                    prefix = 24;
                if (prefix < 24)
                    prefix = 24;   // never enumerate more than 254 hosts

                if (prefix >= 31) {
                    // Point-to-point or host route: the address is the block.
                    if (seen.insert(address).second)
                        hosts.push_back(Ipv4ToString(address));
                    continue;
                }

                ULONG mask = 0xFFFFFFFFu << (32 - prefix);
                ULONG network = address & mask;
                ULONG broadcast = network | ~mask;
                for (ULONG host = network + 1;
                     host < broadcast && hosts.size() < kMaxHosts; ++host) {
                    if (seen.insert(host).second)
                        hosts.push_back(Ipv4ToString(host));
                }
            }
        }
    };

    collect(true);
    collect(false);
    return hosts;
}

static bool BuildEnvBlock(const std::wstring& appData, std::vector<wchar_t>& block,
                          const std::wstring& extraPathDir = L"")
{
    std::map<std::wstring, std::wstring, CaseInsensitiveLess> vars;

    LPWCH raw = GetEnvironmentStringsW();
    if (!raw)
        return false;

    for (LPWCH p = raw; *p; p += wcslen(p) + 1) {
        std::wstring entry(p);
        size_t eq = entry.find(L'=');
        if (eq == std::wstring::npos || eq == 0)
            continue;
        vars[entry.substr(0, eq)] = entry.substr(eq + 1);
    }
    FreeEnvironmentStringsW(raw);

    const int route = g_routeMode.load();
    bool isWarp = route == kRouteWarpV4 || route == kRouteWarpV6;
    bool isWireGuard = route == kRouteWireGuardV4 || route == kRouteWireGuardV6;
    bool isByop = route == kRouteByop;
    bool ipv4 = route == kRouteWireGuardV4 || route == kRouteWarpV4 || route == kRouteByop;
    bool anyProxy = isWarp || isWireGuard || isByop;

    // Every route is exposed to the app as a local HTTP proxy: Cloudflare WARP
    // on port 40000, wireproxy for WireGuard, and the BYOP relay.
    std::wstring proxyHostPort;
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        proxyHostPort = g_routeProxy;
    }
    if (proxyHostPort.empty() && isWarp)
        proxyHostPort = L"127.0.0.1:40000";

    if (anyProxy) {
        // Loopback plus every host on the machine's own subnets, so LAN
        // services (an MCP server on a VM, a NAS) are never sent to the tunnel.
        std::vector<std::wstring> lanHosts = DetectLocalSubnetHosts();
        std::wstring bypass = L"localhost,127.0.0.1,0.0.0.0,::1,[::1],*.local";
        for (const std::wstring& host : lanHosts)
            bypass += L"," + host;
        if (!g_noProxyExtra.empty())
            bypass += L"," + g_noProxyExtra;
        vars.erase(L"HTTP_PROXY");
        vars.erase(L"HTTPS_PROXY");
        vars.erase(L"ALL_PROXY");
        vars.erase(L"NO_PROXY");
        vars.erase(L"no_proxy");

        if (!proxyHostPort.empty()) {
            std::wstring proxy = L"http://" + proxyHostPort;
            vars[L"HTTP_PROXY"] = proxy;
            vars[L"HTTPS_PROXY"] = proxy;
            vars[L"ALL_PROXY"] = proxy;
            vars[L"NO_PROXY"] = bypass;
            vars[L"no_proxy"] = bypass;
        }

        const wchar_t* routeName =
            isWarp ? (ipv4 ? L"cloudflare-ipv4" : L"cloudflare-ipv6")
                   : isWireGuard ? (ipv4 ? L"wireguard-ipv4" : L"wireguard-ipv6")
                                 : L"byop";
        vars[L"OPENCODE_LAUNCHER_ROUTE"] = routeName;
        // Kept for compatibility with the previous launcher name.
        vars[L"OPENCODE_LIMITLESS_ROUTE"] = routeName;

        // Keep the log readable: the LAN expansion can be hundreds of hosts.
        std::wstring bypassSummary = L"localhost,127.0.0.1,0.0.0.0,::1,[::1],*.local";
        if (!lanHosts.empty())
            bypassSummary += L" + " + std::to_wstring(lanHosts.size()) +
                             L" auto LAN hosts";
        if (!g_noProxyExtra.empty())
            bypassSummary += L"," + g_noProxyExtra;

        EmitVerbose(std::wstring(L"> Child environment: OPENCODE_LAUNCHER_ROUTE=") +
                    routeName + L"; HTTP_PROXY/HTTPS_PROXY/ALL_PROXY=" +
                    (proxyHostPort.empty() ? std::wstring(L"(none)")
                                           : L"http://" + proxyHostPort) +
                    L"; NO_PROXY=" + bypassSummary + L".");

        // Node resolves hostnames with the preferred family for the route.
        std::wstring nodeOptions = vars[L"NODE_OPTIONS"];
        if (nodeOptions.find(L"--dns-result-order=") == std::wstring::npos) {
            if (!nodeOptions.empty() && nodeOptions.back() != L' ')
                nodeOptions += L' ';
            nodeOptions += ipv4 ? L"--dns-result-order=ipv4first"
                                : L"--dns-result-order=ipv6first";
            vars[L"NODE_OPTIONS"] = nodeOptions;
        }
        EmitVerbose(L"> Child environment: NODE_OPTIONS=" +
                    vars[L"NODE_OPTIONS"] + L".");
    }

    if (!appData.empty()) {
        std::wstring path = vars[L"PATH"];
        std::wstring npmDir = appData + L"\\npm";
        if (path.find(npmDir) == std::wstring::npos) {
            if (!path.empty() && path.back() != L';')
                path += L';';
            path += npmDir;
            vars[L"PATH"] = path;
        }
    }

    // The batch version appends %ProgramFiles%\nodejs after installing the CLI;
    // keep the same PATH so a freshly installed Node/OpenCode pair still runs.
    std::wstring programFiles = GetEnv(L"ProgramFiles");
    if (!programFiles.empty()) {
        std::wstring nodeDir = programFiles + L"\\nodejs";
        std::wstring path = vars[L"PATH"];
        if (path.find(nodeDir) == std::wstring::npos) {
            if (!path.empty() && path.back() != L';')
                path += L';';
            path += nodeDir;
            vars[L"PATH"] = path;
        }
    }

    // A winget/npm install may be newer than the launcher's own PATH, so make
    // the launched executable's folder visible to it and to its children.
    if (!extraPathDir.empty()) {
        std::wstring path = vars[L"PATH"];
        if (path.find(extraPathDir) == std::wstring::npos) {
            if (!path.empty() && path.back() != L';')
                path += L';';
            path += extraPathDir;
            vars[L"PATH"] = path;
        }
    }

    block.clear();
    for (const auto& kv : vars) {
        block.insert(block.end(), kv.first.begin(), kv.first.end());
        block.push_back(L'=');
        block.insert(block.end(), kv.second.begin(), kv.second.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    EmitVerbose(L"> Child environment prepared: " + std::to_wstring(vars.size()) +
                L" variables; " + std::to_wstring(block.size()) +
                L" UTF-16 code units.");
    return true;
}

