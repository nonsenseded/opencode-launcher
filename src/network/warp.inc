// ---------------------------------------------------------------------------
// WARP download / install / verification
// ---------------------------------------------------------------------------

static std::wstring FormatMegabytes(ULONGLONG bytes)
{
    wchar_t buf[64];
    swprintf_s(buf, L"%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return buf;
}

static bool WinHttpDownload(const std::wstring& url, const std::wstring& dest)
{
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

    EmitVerbose(L"> Download: " + url + L" -> " + dest);

    HINTERNET session = WinHttpOpen(L"OpenCodeLauncher/1.0",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        return false;

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    HINTERNET request = connect
        ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;

    bool ok = false;
    ULONGLONG received = 0;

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
            ULONGLONG total = 0;
            wchar_t lengthBuf[64]{};
            DWORD lengthSize = sizeof(lengthBuf);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH,
                                    WINHTTP_HEADER_NAME_BY_INDEX, lengthBuf, &lengthSize,
                                    WINHTTP_NO_HEADER_INDEX))
            {
                total = _wcstoui64(lengthBuf, nullptr, 10);
            }

            HANDLE file = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE)
            {
                ok = true;
                int lastStep = -1;
                for (;;) {
                    DWORD available = 0;
                    if (!WinHttpQueryDataAvailable(request, &available) || available == 0)
                        break;

                    DWORD want = available > 65536 ? 65536 : available;
                    std::vector<char> buffer(want);
                    DWORD read = 0;
                    if (!WinHttpReadData(request, buffer.data(), want, &read) || read == 0) {
                        ok = false;
                        break;
                    }
                    DWORD written = 0;
                    if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
                        ok = false;
                        break;
                    }
                    received += read;

                    if (total > 0) {
                        int percent = (int)((received * 100) / total);
                        int step = percent / 10;
                        if (step != lastStep) {
                            lastStep = step;
                            EmitLog(L"  Downloading... " + std::to_wstring(percent) + L"%");
                        }
                    }
                }
                CloseHandle(file);
            }
        }
    }

    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);

    if (!ok || received == 0) {
        EmitVerbose(L"! Download failed: " + url);
        DeleteFileW(dest.c_str());
        return false;
    }
    EmitVerbose(L"+ Download complete: " + std::to_wstring(received) +
                L" bytes -> " + dest);
    return true;
}

static bool InstallMsiElevated(const std::wstring& msi)
{
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = L"msiexec.exe";
    std::wstring parameters = L"/i \"" + msi + L"\" /qn /norestart";
    sei.lpParameters = parameters.c_str();
    sei.nShow = SW_HIDE;

    EmitVerbose(L"> Elevating installer: msiexec.exe " + parameters);

    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED)
            EmitLog(L"! Installation was cancelled at the UAC prompt.");
        else
            EmitLog(L"x Could not start the installer (error " + std::to_wstring(err) + L").");
        return false;
    }

    if (!sei.hProcess)
        return false;

    EmitVerbose(L"> Installer PID: " +
                std::to_wstring(GetProcessId(sei.hProcess)) + L".");

    WaitForSingleObject(sei.hProcess, INFINITE);
    DWORD code = (DWORD)-1;
    GetExitCodeProcess(sei.hProcess, &code);
    EmitVerbose(L"> Installer exit code: " + std::to_wstring(code) + L".");
    CloseHandle(sei.hProcess);
    return code == 0 || code == 3010;
}

static bool FetchTrace(std::wstring& body)
{
    body.clear();

    HINTERNET session = WinHttpOpen(L"OpenCodeLauncher/1.0",
                                    WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                    L"127.0.0.1:40000", WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        return false;
    WinHttpSetTimeouts(session, 5000, 5000, 8000, 10000);

    HINTERNET connect = WinHttpConnect(session, L"www.cloudflare.com", 443, 0);
    HINTERNET request = connect
        ? WinHttpOpenRequest(connect, L"GET", L"/cdn-cgi/trace", nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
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
                if (data.size() > 65536)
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

static std::wstring TraceValue(const std::wstring& body, const std::wstring& key)
{
    size_t pos = 0;
    while ((pos = body.find(key, pos)) != std::wstring::npos) {
        if (pos == 0 || body[pos - 1] == L'\n') {
            size_t end = body.find(L'\n', pos);
            std::wstring value = body.substr(pos + key.size(),
                                             end == std::wstring::npos ? std::wstring::npos : end - (pos + key.size()));
            return TrimLine(value);
        }
        pos += key.size();
    }
    return L"";
}

