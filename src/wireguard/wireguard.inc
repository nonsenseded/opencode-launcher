// ---------------------------------------------------------------------------
// WireGuard (userspace wireproxy, IPv4 or IPv6 route)
// ---------------------------------------------------------------------------

static std::vector<std::wstring> SplitList(const std::wstring& value)
{
    std::vector<std::wstring> items;
    size_t start = 0;
    for (;;) {
        size_t comma = value.find(L',', start);
        std::wstring item = TrimSpaces(value.substr(
            start, comma == std::wstring::npos ? std::wstring::npos : comma - start));
        if (!item.empty())
            items.push_back(item);
        if (comma == std::wstring::npos)
            break;
        start = comma + 1;
    }
    return items;
}

static std::wstring JoinList(const std::vector<std::wstring>& items)
{
    std::wstring result;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i)
            result += L", ";
        result += items[i];
    }
    return result;
}

// Randomises every bit after the configured prefix and keeps that prefix.
// The prefix describes the block the user owns:
//   /64  -> keep the first 64 bits, randomise the other 64
//   /96  -> keep the first 96 bits, randomise the other 32
//   /128 -> nothing to randomise
// The result keeps the original prefix length (e.g. still "/64"), unless
// prefixOverride is >= 0, which randomises inside that block instead.
static bool RandomizeIpv6Address(const std::wstring& item, std::wstring& out,
                                 int* prefixOut = nullptr,
                                 int prefixOverride = -1)
{
    out.clear();
    if (prefixOut)
        *prefixOut = 128;

    std::wstring address = item;
    int prefix = 128;
    size_t slash = address.find(L'/');
    if (slash != std::wstring::npos) {
        std::wstring length = TrimSpaces(address.substr(slash + 1));
        address.resize(slash);
        wchar_t* stop = nullptr;
        long value = wcstol(length.c_str(), &stop, 10);
        if (!stop || *stop != L'\0' || value < 0 || value > 128)
            return false;
        prefix = (int)value;
    }
    if (prefixOverride >= 0)
        prefix = prefixOverride;

    IN6_ADDR parsed{};
    if (InetPtonW(AF_INET6, address.c_str(), &parsed) != 1)
        return false;

    unsigned char randomBytes[16]{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, randomBytes, sizeof(randomBytes),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return false;

    unsigned char* bytes = parsed.u.Byte;
    for (int i = 0; i < 16; ++i) {
        int bitStart = i * 8;
        int keepBits = prefix - bitStart;
        if (keepBits <= 0) {
            bytes[i] = randomBytes[i];
        }
        else if (keepBits < 8) {
            unsigned char mask = (unsigned char)(0xFF << (8 - keepBits));
            bytes[i] = (unsigned char)((bytes[i] & mask) | (randomBytes[i] & ~mask));
        }
    }

    wchar_t text[64]{};
    if (!InetNtopW(AF_INET6, &parsed, text, 64))
        return false;

    out = text;
    out += L"/";
    out += std::to_wstring(prefix);
    if (prefixOut)
        *prefixOut = prefix;
    return true;
}

static bool ParseIpv6Prefix(const std::wstring& text, IN6_ADDR& address, int& prefix)
{
    std::wstring value = TrimSpaces(text);
    size_t slash = value.find(L'/');
    if (slash == std::wstring::npos)
        return false;
    std::wstring host = TrimSpaces(value.substr(0, slash));
    std::wstring length = TrimSpaces(value.substr(slash + 1));
    wchar_t* stop = nullptr;
    long parsed = wcstol(length.c_str(), &stop, 10);
    if (!stop || *stop != L'\0' || parsed < 0 || parsed > 128)
        return false;
    IN6_ADDR addr{};
    if (InetPtonW(AF_INET6, host.c_str(), &addr) != 1)
        return false;
    address = addr;
    prefix = (int)parsed;
    return true;
}

static bool Ipv6InPrefix(const IN6_ADDR& address, const IN6_ADDR& prefixAddress,
                         int prefixLength)
{
    int wholeBytes = prefixLength / 8;
    int remainingBits = prefixLength % 8;
    const unsigned char* a = address.u.Byte;
    const unsigned char* p = prefixAddress.u.Byte;
    for (int i = 0; i < wholeBytes; ++i) {
        if (a[i] != p[i])
            return false;
    }
    if (remainingBits) {
        unsigned char mask = (unsigned char)(0xFF << (8 - remainingBits));
        if ((a[wholeBytes] & mask) != (p[wholeBytes] & mask))
            return false;
    }
    return true;
}

// wireproxy's HTTP proxy resolves hostnames through the netstack, so the
// tunnel needs at least one resolver. Native wg-quick configs often omit
// DNS and use the system resolver instead; that cannot work here.
static constexpr wchar_t kDefaultWireGuardDns[] = L"2606:4700:4700::1111";
static constexpr wchar_t kDefaultWireGuardDns4[] = L"1.1.1.1";

static std::wstring Ipv6PrefixText(const IN6_ADDR& address, int prefixLength)
{
    IN6_ADDR masked = address;
    for (int i = 0; i < 16; ++i) {
        int bits = prefixLength - i * 8;
        if (bits <= 0)
            masked.u.Byte[i] = 0;
        else if (bits < 8)
            masked.u.Byte[i] &= (unsigned char)(0xFF << (8 - bits));
    }
    wchar_t text[64]{};
    if (!InetNtopW(AF_INET6, &masked, text, 64))
        return L"";
    return std::wstring(text) + L"/" + std::to_wstring(prefixLength);
}

static bool ParseIpv4Prefix(const std::wstring& text, IN_ADDR& address, int& prefix)
{
    std::wstring value = TrimSpaces(text);
    size_t slash = value.find(L'/');
    std::wstring host = TrimSpaces(value.substr(0, slash));
    int parsed = 32;
    if (slash != std::wstring::npos) {
        std::wstring length = TrimSpaces(value.substr(slash + 1));
        wchar_t* stop = nullptr;
        long number = wcstol(length.c_str(), &stop, 10);
        if (!stop || *stop != L'\0' || number < 0 || number > 32)
            return false;
        parsed = (int)number;
    }
    IN_ADDR addr{};
    if (InetPtonW(AF_INET, host.c_str(), &addr) != 1)
        return false;
    address = addr;
    prefix = parsed;
    return true;
}

static std::wstring Ipv4PrefixText(const IN_ADDR& address, int prefixLength)
{
    unsigned long value = ntohl(address.S_un.S_addr);
    unsigned long mask = prefixLength <= 0
                             ? 0
                             : (prefixLength >= 32
                                    ? 0xFFFFFFFFul
                                    : (0xFFFFFFFFul << (32 - prefixLength)));
    IN_ADDR masked{};
    masked.S_un.S_addr = htonl(value & mask);
    wchar_t text[64]{};
    if (!InetNtopW(AF_INET, &masked, text, 64))
        return L"";
    return std::wstring(text) + L"/" + std::to_wstring(prefixLength);
}

static bool Ipv4InPrefix(const IN_ADDR& address, const IN_ADDR& prefixAddress,
                         int prefixLength)
{
    unsigned long mask = prefixLength <= 0
                             ? 0
                             : (prefixLength >= 32
                                    ? 0xFFFFFFFFul
                                    : (0xFFFFFFFFul << (32 - prefixLength)));
    return (ntohl(address.S_un.S_addr) & mask) ==
           (ntohl(prefixAddress.S_un.S_addr) & mask);
}

