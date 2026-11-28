// ---------------------------------------------------------------------------
// Bring your own proxy (local relay, so Change IP does not restart the app)
// ---------------------------------------------------------------------------

struct ProxyEndpoint
{
    std::wstring scheme;
    std::wstring host;
    int port = 0;
    std::wstring user;
    std::wstring pass;
};

static bool ParseProxyUrl(const std::wstring& url, ProxyEndpoint& ep)
{
    ep = ProxyEndpoint{};
    size_t sep = url.find(L"://");
    if (sep == std::wstring::npos)
        return false;

    ep.scheme = url.substr(0, sep);
    for (wchar_t& c : ep.scheme)
        c = (wchar_t)towlower(c);

    std::wstring rest = url.substr(sep + 3);
    size_t slash = rest.find(L'/');
    if (slash != std::wstring::npos)
        rest.resize(slash);

    size_t at = rest.rfind(L'@');
    if (at != std::wstring::npos) {
        std::wstring cred = rest.substr(0, at);
        rest = rest.substr(at + 1);
        size_t colon = cred.find(L':');
        if (colon != std::wstring::npos) {
            ep.user = cred.substr(0, colon);
            ep.pass = cred.substr(colon + 1);
        }
        else {
            ep.user = cred;
        }
    }

    if (!rest.empty() && rest[0] == L'[') {
        size_t close = rest.find(L']');
        if (close == std::wstring::npos)
            return false;
        ep.host = rest.substr(1, close - 1);
        if (close + 1 < rest.size() && rest[close + 1] == L':')
            ep.port = (int)wcstol(rest.c_str() + close + 2, nullptr, 10);
    }
    else {
        size_t colon = rest.rfind(L':');
        if (colon == std::wstring::npos)
            return false;
        ep.host = rest.substr(0, colon);
        ep.port = (int)wcstol(rest.c_str() + colon + 1, nullptr, 10);
    }

    return !ep.host.empty() && ep.port > 0 && ep.port <= 65535;
}

static std::string Base64Encode(const std::string& input)
{
    static const char* table =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0;
    int valb = -6;
    for (unsigned char c : input) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(table[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6)
        out.push_back(table[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4)
        out.push_back('=');
    return out;
}

// Bounds the handshake phase of a proxy connection. Without this, a proxy that
// accepts TCP but never answers the CONNECT request would block a verification
// worker forever and the launcher would stay on "Setting up..." for good.
// Pass 0 to restore the default (no timeout) for the long-lived relay phase.
static void SetSocketIoTimeout(SOCKET s, DWORD milliseconds)
{
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&milliseconds,
               sizeof(milliseconds));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&milliseconds,
               sizeof(milliseconds));
}

static bool SendAll(SOCKET s, const std::string& data)
{
    size_t sent = 0;
    while (sent < data.size()) {
        int n = send(s, data.data() + sent, (int)(data.size() - sent), 0);
        if (n <= 0)
            return false;
        sent += (size_t)n;
    }
    return true;
}

static bool RecvExact(SOCKET s, void* buffer, int length)
{
    int got = 0;
    while (got < length) {
        int n = recv(s, (char*)buffer + got, length - got, 0);
        if (n <= 0)
            return false;
        got += n;
    }
    return true;
}

static bool RecvUntil(SOCKET s, const char* marker, std::string& out, size_t maxBytes)
{
    out.clear();
    size_t markerLength = strlen(marker);
    for (;;) {
        char c = 0;
        int n = recv(s, &c, 1, 0);
        if (n <= 0)
            return false;
        out.push_back(c);
        if (out.size() > maxBytes)
            return false;
        if (out.size() >= markerLength &&
            out.compare(out.size() - markerLength, markerLength, marker) == 0)
            return true;
    }
}

static bool ConnectTcp(const std::wstring& host, int port, SOCKET& out,
                       int timeoutMs = 8000)
{
    out = INVALID_SOCKET;

    std::string hostA = WideToUtf8(host);
    std::string portA = std::to_string(port);

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* results = nullptr;
    if (getaddrinfo(hostA.c_str(), portA.c_str(), &hints, &results) != 0)
        return false;

    bool ok = false;
    for (addrinfo* ai = results; ai && !ok; ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET)
            continue;

        u_long nonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nonBlocking);

        int rc = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        if (rc == 0) {
            ok = true;
        }
        else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writeSet;
            FD_ZERO(&writeSet);
            FD_SET(s, &writeSet);
            timeval tv{};
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;
            if (select(0, nullptr, &writeSet, nullptr, &tv) > 0) {
                int err = 0;
                int len = sizeof(err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
                if (err == 0)
                    ok = true;
            }
        }

        if (ok) {
            nonBlocking = 0;
            ioctlsocket(s, FIONBIO, &nonBlocking);
            out = s;
        }
        else {
            closesocket(s);
        }
    }

    freeaddrinfo(results);
    return ok;
}

// Opens a tunnel to targetHost:targetPort through the upstream proxy.
static bool ConnectViaUpstream(const ProxyEndpoint& ep, const std::wstring& targetHost,
                               int targetPort, SOCKET& out, int timeoutMs = 8000)
{
    out = INVALID_SOCKET;

    SOCKET s = INVALID_SOCKET;
    if (!ConnectTcp(ep.host, ep.port, s, timeoutMs))
        return false;

    // Every read/write in the proxy handshake is bounded. A dead or silent
    // upstream then fails verification instead of hanging the launcher.
    SetSocketIoTimeout(s, (DWORD)(timeoutMs > 0 ? timeoutMs : 8000));

    std::string scheme = WideToUtf8(ep.scheme);
    std::string hostA = WideToUtf8(targetHost);
    bool ok = false;

    if (scheme == "socks5") {
        bool auth = !ep.user.empty();
        unsigned char greeting[3] = { 5, 1, (unsigned char)(auth ? 2 : 0) };
        if (!SendAll(s, std::string((char*)greeting, 3))) {
            closesocket(s);
            return false;
        }
        unsigned char response[2]{};
        if (!RecvExact(s, response, 2) || response[0] != 5) {
            closesocket(s);
            return false;
        }
        if (response[1] == 2) {
            std::string user = WideToUtf8(ep.user);
            std::string pass = WideToUtf8(ep.pass);
            if (user.size() > 255) user.resize(255);
            if (pass.size() > 255) pass.resize(255);
            std::string authMessage;
            authMessage.push_back(1);
            authMessage.push_back((char)user.size());
            authMessage += user;
            authMessage.push_back((char)pass.size());
            authMessage += pass;
            if (!SendAll(s, authMessage)) {
                closesocket(s);
                return false;
            }
            unsigned char authResponse[2]{};
            if (!RecvExact(s, authResponse, 2) || authResponse[1] != 0) {
                closesocket(s);
                return false;
            }
        }
        else if (response[1] != 0) {
            closesocket(s);
            return false;
        }

        std::string request;
        request.push_back(5);
        request.push_back(1);
        request.push_back(0);

        IN_ADDR v4{};
        IN6_ADDR v6{};
        if (InetPtonA(AF_INET, hostA.c_str(), &v4) == 1) {
            request.push_back(1);
            request.append((char*)&v4, 4);
        }
        else if (InetPtonA(AF_INET6, hostA.c_str(), &v6) == 1) {
            request.push_back(4);
            request.append((char*)&v6, 16);
        }
        else {
            if (hostA.size() > 255)
                hostA.resize(255);
            request.push_back(3);
            request.push_back((char)hostA.size());
            request += hostA;
        }
        request.push_back((char)((targetPort >> 8) & 0xFF));
        request.push_back((char)(targetPort & 0xFF));

        if (!SendAll(s, request)) {
            closesocket(s);
            return false;
        }
        unsigned char head[4]{};
        if (!RecvExact(s, head, 4) || head[0] != 5 || head[1] != 0) {
            closesocket(s);
            return false;
        }
        int addressLength = 0;
        if (head[3] == 1) {
            addressLength = 4;
        }
        else if (head[3] == 4) {
            addressLength = 16;
        }
        else if (head[3] == 3) {
            unsigned char length = 0;
            if (!RecvExact(s, &length, 1)) {
                closesocket(s);
                return false;
            }
            addressLength = length;
        }
        else {
            closesocket(s);
            return false;
        }
        std::vector<char> skip((size_t)addressLength + 2);
        if (!RecvExact(s, skip.data(), (int)skip.size())) {
            closesocket(s);
            return false;
        }
        ok = true;
    }
    else if (scheme == "socks4") {
        std::string request;
        request.push_back(4);
        request.push_back(1);
        request.push_back((char)((targetPort >> 8) & 0xFF));
        request.push_back((char)(targetPort & 0xFF));

        IN_ADDR v4{};
        bool isV4 = InetPtonA(AF_INET, hostA.c_str(), &v4) == 1;
        if (isV4) {
            request.append((char*)&v4, 4);
        }
        else {
            request.push_back(0);
            request.push_back(0);
            request.push_back(0);
            request.push_back(1);
        }
        request += WideToUtf8(ep.user);
        request.push_back(0);
        if (!isV4) {
            request += hostA;
            request.push_back(0);
        }

        if (!SendAll(s, request)) {
            closesocket(s);
            return false;
        }
        unsigned char response[8]{};
        if (!RecvExact(s, response, 8) || response[1] != 0x5A) {
            closesocket(s);
            return false;
        }
        ok = true;
    }
    else {
        // http and https. The relay treats an https upstream as a plain HTTP
        // CONNECT proxy: many list entries marked https accept that, and the
        // ones that do not simply fail verification and are skipped.
        std::string request = "CONNECT " + hostA + ":" + std::to_string(targetPort) +
                              " HTTP/1.1\r\n";
        request += "Host: " + hostA + ":" + std::to_string(targetPort) + "\r\n";
        if (!ep.user.empty()) {
            std::string credentials = WideToUtf8(ep.user) + ":" + WideToUtf8(ep.pass);
            request += "Proxy-Authorization: Basic " + Base64Encode(credentials) + "\r\n";
        }
        request += "Proxy-Connection: keep-alive\r\n\r\n";

        if (!SendAll(s, request)) {
            closesocket(s);
            return false;
        }
        std::string response;
        if (!RecvUntil(s, "\r\n\r\n", response, 32768)) {
            closesocket(s);
            return false;
        }
        if (response.rfind("HTTP/", 0) != 0) {
            closesocket(s);
            return false;
        }
        size_t space = response.find(' ');
        if (space == std::string::npos) {
            closesocket(s);
            return false;
        }
        int code = atoi(response.c_str() + space + 1);
        if (code < 200 || code >= 300) {
            closesocket(s);
            return false;
        }
        ok = true;
    }

    if (!ok) {
        closesocket(s);
        return false;
    }
    // The handshake is done; relayed traffic may idle for as long as the app
    // needs, so clear the handshake timeout.
    SetSocketIoTimeout(s, 0);
    out = s;
    return true;
}

static void RelayLoop(SOCKET client, SOCKET upstream, unsigned long long generation)
{
    char buffer[16384];
    for (;;) {
        if (g_byopStop.load() || g_byopGeneration.load() != generation)
            break;

        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(client, &readSet);
        FD_SET(upstream, &readSet);

        timeval tv{};
        tv.tv_sec = 1;
        int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready < 0)
            break;
        if (ready == 0)
            continue;

        if (FD_ISSET(client, &readSet)) {
            int n = recv(client, buffer, sizeof(buffer), 0);
            if (n <= 0)
                break;
            if (!SendAll(upstream, std::string(buffer, (size_t)n)))
                break;
        }
        if (FD_ISSET(upstream, &readSet)) {
            int n = recv(upstream, buffer, sizeof(buffer), 0);
            if (n <= 0)
                break;
            if (!SendAll(client, std::string(buffer, (size_t)n)))
                break;
        }
    }

    shutdown(client, SD_BOTH);
    shutdown(upstream, SD_BOTH);
    closesocket(client);
    closesocket(upstream);
}

static std::wstring GetByopCurrent()
{
    std::lock_guard<std::mutex> lock(g_byopMutex);
    return g_byopCurrent;
}

static void SetByopCurrent(const std::wstring& url)
{
    std::lock_guard<std::mutex> lock(g_byopMutex);
    g_byopCurrent = url;
    g_byopGeneration.fetch_add(1);
}

static bool ParseHostPort(const std::string& value, std::wstring& host, int& port)
{
    std::string v = value;
    if (!v.empty() && v[0] == '[') {
        size_t close = v.find(']');
        if (close == std::string::npos)
            return false;
        host = BytesToWide(v.substr(1, close - 1));
        if (close + 1 < v.size() && v[close + 1] == ':')
            port = atoi(v.c_str() + close + 2);
    }
    else {
        size_t colon = v.rfind(':');
        if (colon == std::string::npos)
            return false;
        host = BytesToWide(v.substr(0, colon));
        port = atoi(v.c_str() + colon + 1);
    }
    return !host.empty() && port > 0 && port <= 65535;
}

static bool ParseAbsoluteUri(const std::wstring& uri, std::wstring& host,
                             int& port, std::wstring& path)
{
    size_t sep = uri.find(L"://");
    if (sep == std::wstring::npos)
        return false;

    std::wstring scheme = uri.substr(0, sep);
    std::wstring rest = uri.substr(sep + 3);
    size_t slash = rest.find(L'/');
    std::wstring authority = slash == std::wstring::npos ? rest : rest.substr(0, slash);
    path = slash == std::wstring::npos ? L"/" : rest.substr(slash);
    port = _wcsicmp(scheme.c_str(), L"https") == 0 ? 443 : 80;

    if (!authority.empty() && authority[0] == L'[') {
        size_t close = authority.find(L']');
        if (close == std::wstring::npos)
            return false;
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size() && authority[close + 1] == L':')
            port = (int)wcstol(authority.c_str() + close + 2, nullptr, 10);
    }
    else {
        size_t colon = authority.rfind(L':');
        if (colon != std::wstring::npos) {
            host = authority.substr(0, colon);
            port = (int)wcstol(authority.c_str() + colon + 1, nullptr, 10);
        }
        else {
            host = authority;
        }
    }

    return !host.empty() && port > 0 && port <= 65535;
}

static void HandleByopClient(SOCKET client)
{
    // A client that opens the relay port but never sends a request must not
    // leak a thread forever.
    SetSocketIoTimeout(client, 15000);

    std::string header;
    if (!RecvUntil(client, "\r\n\r\n", header, 65536)) {
        closesocket(client);
        return;
    }
    SetSocketIoTimeout(client, 0);

    size_t eol = header.find("\r\n");
    std::string firstLine = header.substr(0, eol == std::string::npos ? header.size() : eol);
    size_t firstSpace = firstLine.find(' ');
    size_t lastSpace = firstLine.rfind(' ');
    if (firstSpace == std::string::npos || lastSpace == std::string::npos ||
        lastSpace <= firstSpace) {
        closesocket(client);
        return;
    }

    std::string method = firstLine.substr(0, firstSpace);
    std::string target = firstLine.substr(firstSpace + 1, lastSpace - firstSpace - 1);

    ProxyEndpoint endpoint;
    std::wstring current = GetByopCurrent();
    if (current.empty() || !ParseProxyUrl(current, endpoint)) {
        closesocket(client);
        return;
    }
    unsigned long long generation = g_byopGeneration.load();

    if (method == "CONNECT") {
        std::wstring host;
        int port = 0;
        if (!ParseHostPort(target, host, port)) {
            closesocket(client);
            return;
        }

        SOCKET upstream = INVALID_SOCKET;
        if (!ConnectViaUpstream(endpoint, host, port, upstream)) {
            const char* fail = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
            send(client, fail, (int)strlen(fail), 0);
            closesocket(client);
            return;
        }

        const char* ok = "HTTP/1.1 200 Connection Established\r\n\r\n";
        if (!SendAll(client, ok)) {
            closesocket(client);
            closesocket(upstream);
            return;
        }
        RelayLoop(client, upstream, generation);
        return;
    }

    // Plain HTTP: the client sent an absolute URI. Turn it into an origin-form
    // request after opening a tunnel to the target.
    std::wstring uri = BytesToWide(target);
    std::wstring host;
    std::wstring path;
    int port = 80;
    if (!ParseAbsoluteUri(uri, host, port, path)) {
        closesocket(client);
        return;
    }

    SOCKET upstream = INVALID_SOCKET;
    if (!ConnectViaUpstream(endpoint, host, port, upstream)) {
        const char* fail = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
        send(client, fail, (int)strlen(fail), 0);
        closesocket(client);
        return;
    }

    std::string rebuilt = method + " " + WideToUtf8(path) + " HTTP/1.1\r\n";
    size_t lineStart = (eol == std::string::npos) ? header.size() : eol + 2;
    while (lineStart < header.size()) {
        size_t lineEnd = header.find("\r\n", lineStart);
        if (lineEnd == std::string::npos)
            break;
        std::string line = header.substr(lineStart, lineEnd - lineStart);
        if (line.empty())
            break;

        std::string lower = line;
        for (char& c : lower)
            c = (char)tolower((unsigned char)c);
        if (lower.rfind("proxy-connection:", 0) != 0 &&
            lower.rfind("proxy-authorization:", 0) != 0) {
            rebuilt += line + "\r\n";
        }
        lineStart = lineEnd + 2;
    }
    rebuilt += "\r\n";

    if (!SendAll(upstream, rebuilt)) {
        closesocket(client);
        closesocket(upstream);
        return;
    }
    RelayLoop(client, upstream, generation);
}

static void ByopAcceptLoop()
{
    while (!g_byopStop.load()) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(g_byopListen, &readSet);
        timeval tv{};
        tv.tv_usec = 200000;
        int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready <= 0)
            continue;

        SOCKET client = accept(g_byopListen, nullptr, nullptr);
        if (client == INVALID_SOCKET)
            continue;

        std::thread([client]() { HandleByopClient(client); }).detach();
    }
}

static void StopByopRelay()
{
    if (g_byopRunning.load() || g_byopListen != INVALID_SOCKET) {
        EmitVerbose(L"> Stopping the BYOP relay (port " +
                    std::to_wstring(g_byopPort) + L")...");
    }
    g_byopStop.store(true);
    if (g_byopListen != INVALID_SOCKET) {
        closesocket(g_byopListen);
        g_byopListen = INVALID_SOCKET;
    }
    if (g_byopThread.joinable())
        g_byopThread.join();
    if (g_byopRunning.load())
        EmitVerbose(L"+ BYOP relay stopped.");
    g_byopRunning.store(false);
    g_byopPort = 0;
}

static bool StartByopRelay(std::wstring& proxyHostPort, std::wstring& error)
{
    proxyHostPort.clear();
    error.clear();
    StopByopRelay();

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        error = L"Could not create the BYOP relay socket.";
        return false;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;

    if (bind(listener, (sockaddr*)&address, sizeof(address)) != 0 ||
        listen(listener, 64) != 0) {
        closesocket(listener);
        error = L"Could not bind the BYOP relay to a local port.";
        return false;
    }

    sockaddr_in bound{};
    int length = sizeof(bound);
    if (getsockname(listener, (sockaddr*)&bound, &length) != 0) {
        closesocket(listener);
        error = L"Could not read the BYOP relay port.";
        return false;
    }

    g_byopPort = ntohs(bound.sin_port);
    g_byopListen = listener;
    g_byopStop.store(false);
    g_byopRunning.store(true);
    g_byopThread = std::thread(ByopAcceptLoop);

    proxyHostPort = L"127.0.0.1:" + std::to_wstring(g_byopPort);
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        g_routeProxy = proxyHostPort;
    }
    EmitLog(L"+ BYOP relay listening on " + proxyHostPort);
    return true;
}

static bool FetchUrlText(const std::wstring& url, std::wstring& text)
{
    text.clear();

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url.c_str(), (DWORD)url.size(), 0, &uc))
        return false;

    bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0)
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);

    HINTERNET session = WinHttpOpen(L"OpenCodeLauncher/1.0",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        return false;

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY,
                     &redirectPolicy, sizeof(redirectPolicy));
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    HINTERNET request = connect
        ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;

    std::string data;
    if (request &&
        WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                                WINHTTP_NO_HEADER_INDEX) && status == 200) {
            for (;;) {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available) || available == 0)
                    break;
                DWORD want = available > 65536 ? 65536 : available;
                std::vector<char> buffer(want);
                DWORD read = 0;
                if (!WinHttpReadData(request, buffer.data(), want, &read) || read == 0)
                    break;
                data.append(buffer.data(), read);
                if (data.size() > 8 * 1024 * 1024)
                    break;
            }
        }
    }

    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);

    if (data.empty())
        return false;
    text = BytesToWide(data);
    return !text.empty();
}

static std::vector<std::wstring> ParseProxyList(const std::wstring& text)
{
    std::vector<std::wstring> entries;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(L'\n', start);
        std::wstring line = TrimSpaces(text.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (!line.empty() && line[0] != L'#' && line.find(L"://") != std::wstring::npos)
            entries.push_back(line);
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
    return entries;
}

static void ShuffleVector(std::vector<std::wstring>& values)
{
    for (size_t i = values.size(); i > 1; --i) {
        unsigned int random = 0;
        if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, (PUCHAR)&random, sizeof(random),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
            random = (unsigned int)i;
        size_t j = random % i;
        std::swap(values[i - 1], values[j]);
    }
}

static bool VerifyUpstream(const std::wstring& url)
{
    ProxyEndpoint endpoint;
    if (!ParseProxyUrl(url, endpoint))
        return false;
    SOCKET socketOut = INVALID_SOCKET;
    if (!ConnectViaUpstream(endpoint, L"api.ipify.org", 443, socketOut, 4000))
        return false;
    closesocket(socketOut);
    return true;
}

// Picks a working upstream. With an explicit [byop] proxy the entry is used
// as-is; otherwise the proxy list is downloaded, shuffled, and the first
// working candidate (tested in parallel) wins.
static bool PickByopUpstream(const std::wstring& exclude, std::wstring& chosen)
{
    chosen.clear();

    std::vector<std::wstring> candidates;
    if (!g_byopProxy.empty()) {
        candidates.push_back(g_byopProxy);
        EmitVerbose(L"> Using the configured [byop] proxy instead of the list.");
    }
    else {
        std::wstring listUrl = g_byopList.empty() ? kDefaultByopList : g_byopList;
        EmitLog(L"> Downloading the proxy list: " + listUrl);
        std::wstring text;
        if (!FetchUrlText(listUrl, text)) {
            EmitLog(L"x Could not download the proxy list.");
            return false;
        }
        candidates = ParseProxyList(text);
        EmitLog(L"+ Proxy list loaded: " + std::to_wstring(candidates.size()) + L" entries.");
        if (candidates.empty())
            return false;
        ShuffleVector(candidates);
        EmitVerbose(L"> Proxy list shuffled.");
        if (candidates.size() > 160) {
            candidates.resize(160);
            EmitVerbose(L"> Testing capped at 160 candidates.");
        }
    }

    if (!exclude.empty()) {
        size_t before = candidates.size();
        candidates.erase(std::remove(candidates.begin(), candidates.end(), exclude),
                         candidates.end());
        EmitVerbose(L"> Excluded the current upstream; " +
                    std::to_wstring(before - candidates.size()) + L" candidate(s) removed.");
    }
    if (candidates.empty())
        return false;

    if (!g_byopProxy.empty()) {
        EmitLog(L"> Testing the configured upstream: " + candidates[0]);
        if (!VerifyUpstream(candidates[0])) {
            EmitLog(L"x The configured upstream did not accept a CONNECT tunnel.");
            return false;
        }
        chosen = candidates[0];
        return true;
    }

    EmitLog(L"> Testing " + std::to_wstring(candidates.size()) +
            L" proxies in parallel for a working tunnel...");

    std::atomic<size_t> next{0};
    std::atomic<bool> found{false};
    std::mutex foundMutex;
    std::wstring foundUrl;

    // Hard cap for the whole probe. Together with the per-socket handshake
    // timeout this guarantees that setup cannot sit on "Setting up..." forever.
    const ULONGLONG probeDeadline = GetTickCount64() + 30000;

    size_t workers = 16;
    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (size_t w = 0; w < workers; ++w) {
        threads.emplace_back([&]() {
            while (!found.load() && GetTickCount64() < probeDeadline) {
                size_t index = next.fetch_add(1);
                if (index >= candidates.size())
                    break;
                if (VerifyUpstream(candidates[index])) {
                    std::lock_guard<std::mutex> lock(foundMutex);
                    if (!found.load()) {
                        found.store(true);
                        foundUrl = candidates[index];
                    }
                    break;
                }
            }
        });
    }
    for (std::thread& thread : threads)
        thread.join();

    if (foundUrl.empty()) {
        EmitLog(GetTickCount64() >= probeDeadline
                    ? L"x The proxy test timed out; none of the tested proxies "
                      L"accepted a CONNECT tunnel in 30 seconds."
                    : L"x None of the tested proxies accepted a CONNECT tunnel.");
        return false;
    }

    chosen = foundUrl;
    EmitLog(L"+ Working upstream found: " + chosen);
    return true;
}

static bool SetupByop(std::wstring& proxyHostPort)
{
    proxyHostPort.clear();

    std::wstring chosen;
    if (!PickByopUpstream(L"", chosen))
        return false;

    SetByopCurrent(chosen);
    EmitLog(L"+ BYOP upstream: " + chosen);

    std::wstring error;
    if (!StartByopRelay(proxyHostPort, error)) {
        EmitLog(L"x " + error);
        return false;
    }

    // Verify real HTTPS egress through the relay before launching the app. A
    // proxy that only accepts CONNECT but carries no traffic would otherwise
    // launch OpenCode into a permanently stuck "Initializing" window. One
    // alternate upstream is tried before giving up.
    std::wstring ip;
    if (!FetchPublicIpAuto(ip, false)) {
        EmitLog(L"! The selected upstream cannot carry traffic through the relay; "
                L"trying another...");
        std::wstring next;
        if (!PickByopUpstream(GetByopCurrent(), next)) {
            EmitLog(L"x The BYOP relay could not reach the internet.");
            return false;
        }
        SetByopCurrent(next);
        EmitLog(L"+ BYOP upstream changed to: " + next);
        ip.clear();
        if (!FetchPublicIpAuto(ip, false)) {
            EmitLog(L"x The BYOP relay could not reach the internet through the "
                    L"new upstream either.");
            return false;
        }
    }
    EmitLog(L"+ BYOP egress: " + ip);
    return true;
}

static bool ChangeByopUpstream()
{
    // Verify through the running relay, not just with a bare CONNECT: a dead
    // upstream must not be reported as a successful Change IP.
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::wstring chosen;
        if (!PickByopUpstream(GetByopCurrent(), chosen))
            return false;
        SetByopCurrent(chosen);

        std::wstring ip;
        if (FetchPublicIpAuto(ip, false)) {
            EmitLog(L"+ BYOP upstream changed to: " + chosen);
            EmitLog(L"+ BYOP egress: " + ip);
            return true;
        }
        EmitLog(L"! The new upstream cannot carry traffic; trying another...");
    }
    EmitLog(L"x No BYOP upstream could carry traffic through the relay.");
    return false;
}

