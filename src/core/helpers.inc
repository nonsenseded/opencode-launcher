// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

static std::wstring GetEnv(const wchar_t* name)
{
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0)
        return L"";
    std::wstring value(n, L'\0');
    DWORD written = GetEnvironmentVariableW(name, value.data(), n);
    value.resize(written);
    return value;
}

static bool IsProcessElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    bool elevated = GetTokenInformation(token, TokenElevation, &elevation,
                                        size, &size) &&
                    elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
}

static std::wstring CurrentDirectoryText()
{
    DWORD needed = GetCurrentDirectoryW(0, nullptr);
    if (needed == 0)
        return L"";
    std::wstring dir(needed, L'\0');
    DWORD written = GetCurrentDirectoryW(needed, dir.data());
    dir.resize(written);
    return dir;
}

static bool FileExists(const std::wstring& path)
{
    if (path.empty())
        return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring FindOnPath(const wchar_t* name)
{
    wchar_t buf[MAX_PATH * 4];
    DWORD n = SearchPathW(nullptr, name, nullptr, (DWORD)_countof(buf), buf, nullptr);
    if (n > 0 && n < _countof(buf))
        return buf;
    return L"";
}

static std::wstring BytesToWide(const std::string& data)
{
    if (data.empty())
        return L"";

    auto convert = [&](UINT cp, DWORD flags) -> std::wstring {
        int n = MultiByteToWideChar(cp, flags, data.data(), (int)data.size(), nullptr, 0);
        if (n <= 0)
            return L"";
        std::wstring w(n, L'\0');
        MultiByteToWideChar(cp, flags, data.data(), (int)data.size(), w.data(), n);
        return w;
    };

    std::wstring w = convert(CP_UTF8, MB_ERR_INVALID_CHARS);
    if (w.empty())
        w = convert(CP_OEMCP, 0);
    if (w.empty())
        w = convert(CP_ACP, 0);
    return w;
}

static std::wstring TrimLine(std::wstring line)
{
    while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n'))
        line.pop_back();
    return line;
}

static std::wstring TrimSpaces(const std::wstring& text)
{
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && iswspace(text[begin]))
        ++begin;
    while (end > begin && iswspace(text[end - 1]))
        --end;
    return text.substr(begin, end - begin);
}

static bool EqualsIgnoreCase(const std::wstring& a, const wchar_t* b)
{
    return _wcsicmp(a.c_str(), b) == 0;
}

static std::wstring ExeDirectory()
{
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
        if (n == 0)
            return L"";
        if (n < buf.size() - 1) {
            std::wstring path(buf.data(), n);
            size_t slash = path.find_last_of(L"\\/");
            return slash == std::wstring::npos ? L"" : path.substr(0, slash);
        }
        if (buf.size() >= 32768)
            return L"";
        buf.resize(buf.size() * 2);
    }
}

static std::string WideToUtf8(const std::wstring& text)
{
    if (text.empty())
        return {};

    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
                                nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(),
                        out.data(), n, nullptr, nullptr);
    return out;
}

static bool ReadTextFile(const std::wstring& path, std::wstring& text)
{
    text.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        return false;
    }

    std::string data((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    BOOL ok = ReadFile(file, data.data(), (DWORD)data.size(), &read, nullptr);
    CloseHandle(file);
    if (!ok || read == 0)
        return false;
    data.resize(read);

    // Drop a UTF-8 BOM; WireGuard configs are plain UTF-8.
    if (data.size() >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF)
        data.erase(0, 3);

    text = BytesToWide(data);
    return !text.empty();
}

static bool WriteTextFile(const std::wstring& path, const std::wstring& text)
{
    std::string data = WideToUtf8(text);
    if (data.empty())
        return false;

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    BOOL ok = WriteFile(file, data.data(), (DWORD)data.size(), &written, nullptr);
    CloseHandle(file);
    return ok && written == data.size();
}

static std::wstring WireGuardStateDir()
{
    // Portable layout: user-facing files live next to the executable and
    // generated runtime files go into a small "runtime" subfolder.
    std::wstring dir = ExeDirectory();
    if (dir.empty())
        return L"";
    dir += L"\\runtime";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// Used-address bookkeeping lives next to the launcher so the portable folder
// carries its own history.
static std::wstring BlockStateDir()
{
    return ExeDirectory();
}

// The files used to live in %LOCALAPPDATA%\OpenCodeLauncher. Import them once
// so addresses already used today are not handed out again after the move.
static void MigrateLegacyBlockState()
{
    std::wstring exeDir = ExeDirectory();
    if (exeDir.empty())
        return;

    std::wstring legacy = GetEnv(L"LOCALAPPDATA");
    if (legacy.empty())
        legacy = GetEnv(L"APPDATA");
    if (legacy.empty())
        return;
    legacy += L"\\OpenCodeLauncher";

    static const wchar_t* names[] = { L"wireguard-used-64.txt",
                                      L"wireguard-used-ip.txt" };
    for (const wchar_t* name : names) {
        std::wstring dest = exeDir + L"\\" + name;
        if (FileExists(dest))
            continue;
        std::wstring src = legacy + L"\\" + name;
        if (!FileExists(src))
            continue;
        if (CopyFileW(src.c_str(), dest.c_str(), TRUE))
            EmitVerbose(L"> Imported legacy used-address state: " + dest);
    }
}

// IPv6 keeps one key per /64; IPv4 keeps the complete address.
static std::wstring BlockStateFile(bool ipv4)
{
    std::wstring dir = BlockStateDir();
    if (dir.empty())
        return L"";
    return dir + (ipv4 ? L"\\wireguard-used-ip.txt"
                       : L"\\wireguard-used-64.txt");
}

// 00:00 UTC reset: only entries carrying today's UTC date are kept.
static std::wstring UtcDateString()
{
    SYSTEMTIME st{};
    GetSystemTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
    return buf;
}

static std::wstring UtcTimeString()
{
    SYSTEMTIME st{};
    GetSystemTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

