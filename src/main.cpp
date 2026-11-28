// OpenCode Launcher - compact Win32 launcher for OpenCode.
//
// This launcher is a modified fork of source handed over by 0xharmony
// (legacy repositories: opencode-by-harmonyxbt-source and
// opencode-by-harmonyxbt-desktop-source). It contains no OpenCode code and is
// not affiliated with OpenCode. See README and THIRD_PARTY_NOTICES.md.
//
//   1. Find OpenCode in the selected mode: the desktop app (OpenCode.exe from
//      the Electron build) or the terminal CLI (opencode.exe). If it is
//      missing, offer to install it automatically with winget (the CLI also
//      falls back to npm when winget is unavailable).
//   2. Bring up one of five selectable routes:
//        - Cloudflare IPv4 / Cloudflare IPv6 (Cloudflare WARP),
//        - WireGuard IPv4 / WireGuard IPv6 (userspace wireproxy),
//        - bring your own proxy (a local relay in front of an external proxy).
//   3. Launch the app with the local HTTP proxy injected. The desktop gets the
//      Chromium proxy switch and the child environment block; the CLI is
//      started in a new console (the Windows default terminal) with the proxy
//      environment only.
//   4. Change IP without restarting the app: only the local tunnel/relay is
//      rebuilt on the same local port, so the app keeps its proxy setting.
//      WireGuard always rotates to a fresh address inside the routed block,
//      and the launcher repeats the change automatically every 10 minutes.
//
// The desktop app keeps its own window. This process is only the launcher
// panel: no embedded console and no CLI interface.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <winhttp.h>
#include <winver.h>
#include <bcrypt.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <iphlpapi.h>

#include "resource_ids.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <psapi.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "version.lib")

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

#define ID_START     1002
#define ID_CHANGE_IP 1003
#define ID_STOP      1004
#define ID_ROUTE     1005
#define ID_CONFIG    1006
#define ID_APP_MODE  1007

// Embedded wireproxy binary (see src/resources.rc).
#define IDR_WIREPROXY 102

#define LAUNCHER_WIDEN2(x) L##x
#define LAUNCHER_WIDEN(x) LAUNCHER_WIDEN2(x)

static constexpr UINT WM_APP_BUSY   = WM_APP + 2;
static constexpr UINT WM_APP_STATUS = WM_APP + 5;
static constexpr UINT WM_APP_IP     = WM_APP + 7;
static constexpr UINT WM_APP_LOG    = WM_APP + 8;
static constexpr UINT WM_APP_REFRESH = WM_APP + 9;

static HWND g_main = nullptr;
static HWND g_status = nullptr;
static HWND g_start = nullptr;
static HWND g_changeIp = nullptr;
static HWND g_stop = nullptr;
static HWND g_routeButton = nullptr;
static HWND g_configButton = nullptr;
static HWND g_appButton = nullptr;
static HBRUSH g_bgBrush = nullptr;
static HBRUSH g_borderBrush = nullptr;
static HFONT g_buttonFont = nullptr;
static HFONT g_statusFont = nullptr;
static HFONT g_titleFont = nullptr;
static HFONT g_bodyFont = nullptr;
static HFONT g_labelFont = nullptr;
static HFONT g_logFont = nullptr;
static HFONT g_markFont = nullptr;
static HICON g_icon = nullptr;
static float g_scale = 1.0f;
static std::atomic<bool> g_busy{false};
static std::atomic<bool> g_closing{false};
static std::wstring g_statusText;
static std::wstring g_ipText;

// Routes. The user picks one of five; the pipeline activates it.
enum RouteMode
{
    kRouteNone = 0,
    kRouteWireGuardV4 = 1,
    kRouteWireGuardV6 = 2,
    kRouteWarpV4 = 3,
    kRouteWarpV6 = 4,
    kRouteByop = 5
};

static std::atomic<int> g_routeMode{kRouteNone};
static std::atomic<int> g_selectedRoute{kRouteWireGuardV6};

static const wchar_t* RouteName(int route)
{
    switch (route) {
    case kRouteWireGuardV4: return L"WireGuard IPv4";
    case kRouteWireGuardV6: return L"WireGuard IPv6";
    case kRouteWarpV4:      return L"Cloudflare IPv4";
    case kRouteWarpV6:      return L"Cloudflare IPv6";
    case kRouteByop:        return L"Bring your own proxy";
    default:                return L"Not connected";
    }
}

static bool RouteIsIpv4(int route)
{
    return route == kRouteWireGuardV4 || route == kRouteWarpV4 || route == kRouteByop;
}

static bool RouteIsWireGuard(int route)
{
    return route == kRouteWireGuardV4 || route == kRouteWireGuardV6;
}

static bool RouteIsWarp(int route)
{
    return route == kRouteWarpV4 || route == kRouteWarpV6;
}
// WireGuard configs can live in <exe>\wireguard\*.conf. "random" picks one per
// Start/Change IP; any other value is a file name in that folder.
struct WireGuardConfigEntry
{
    std::wstring name;
    std::wstring path;
    bool usable = true;
};

static std::wstring g_wireGuardConfig;
static std::wstring g_wireGuardSelection = L"random";
static std::wstring g_wireGuardActiveConfig;
static std::mutex g_wireGuardConfigMutex;
// Optional routed IPv6 block (for example "2001:db8::/32"). When set,
// every launch picks a fresh source address inside it and leaves the other
// Interface Address entries (such as the transport /64) untouched. With
// multiple configs, a block found in the config itself (Address/PostUp) wins.
static std::wstring g_wireGuardRandomize;
// Uniqueness is always on: a WireGuard /64 that was already used today (UTC)
// is never picked again. The set resets at 00:00 UTC, so there is no toggle.
// Extra diagnostic lines. On by default; [general] verbose=false in settings.ini
// keeps the log to the short user-facing summary.
static std::atomic<bool> g_verbose{true};
static std::mutex g_blockMutex;
static std::mutex g_routeMutex;
// settings.ini is written by the UI thread (route/config/app changes) and by
// the setup worker (auto-detected routed blocks and placeholders). Serialise
// profile API access so the two never rewrite the file at the same time.
static std::recursive_mutex g_settingsMutex;
static std::wstring g_routeProxy;   // "127.0.0.1:port" for every route

// Userspace WireGuard proxy (wireproxy.exe). It runs as a normal child
// process, so it never installs a Windows tunnel service or changes routes.
static HANDLE g_wireProxyProcess = nullptr;
static HANDLE g_wireProxyJob = nullptr;
static DWORD g_wireProxyPid = 0;
static std::atomic<bool> g_wireProxyRunning{false};
static std::atomic<bool> g_warpManaged{false};
static std::wstring g_wireProxyConfigPath;
static std::wstring g_wireProxyExtractedPath;
// Last captured wireproxy stdout/stderr lines, used by the early-exit dump.
static std::mutex g_wireProxyOutputMutex;
static std::deque<std::wstring> g_wireProxyOutputTail;
static int g_wireProxyPort = 0;
static int g_wireProxyHealthPort = 0;

// Bring-your-own-proxy: a local relay forwards to the selected upstream proxy.
// The upstream can be swapped at runtime, so Change IP never restarts the app.
static std::wstring g_byopProxy;     // explicit upstream URL from settings
static std::wstring g_byopList;      // list URL or local file path

// Extra hosts appended to NO_PROXY for the app we launch. The tunnel proxy is
// a local egress, so anything on the LAN (an MCP server on a VM, a dev box)
// must bypass it or the request is answered by the proxy instead of the host.
static std::wstring g_noProxyExtra;
static std::wstring g_byopCurrent;   // upstream currently used by the relay
static std::mutex g_byopMutex;
static SOCKET g_byopListen = INVALID_SOCKET;
static std::thread g_byopThread;
static std::atomic<bool> g_byopStop{false};
static std::atomic<bool> g_byopRunning{false};
// Bumped whenever the upstream changes, so open relay tunnels recycle and the
// app reconnects through the new address after Change IP.
static std::atomic<unsigned long long> g_byopGeneration{0};
static int g_byopPort = 0;

static constexpr wchar_t kWireProxyDownloadUrl[] =
    L"https://github.com/windtf/wireproxy/releases/download/v1.1.3/wireproxy_windows_amd64.tar.gz";
static constexpr wchar_t kWireProxyDownloadHash[] =
    L"bce041ea9fe0f8a3351301dcbe29cdf6a523bb25cf9c62f17ebb5699a8051d0f";

// Default proxy list used for bring-your-own-proxy testing.
static constexpr wchar_t kDefaultByopList[] =
    L"https://raw.githubusercontent.com/proxifly/free-proxy-list/main/proxies/all/data.txt";

// Launcher panel state. The desktop app owns its own window, so this process
// only keeps the panel, the tunnel and the launched child process.
static std::vector<std::wstring> g_logLines;
static std::mutex g_logMutex;
static HANDLE g_logFile = INVALID_HANDLE_VALUE;
static std::wstring g_logPath;
static bool g_logFileReady = false;
static RECT g_panelRect{};
// Painted activity console: scroll position, follow-bottom state, custom
// scrollbar hit areas and drag state.
static int g_logScroll = 0;
static bool g_logFollow = true;
static bool g_logScrollHover = false;
static bool g_logScrollDrag = false;
static int g_logDragOffset = 0;
static int g_logLastTotal = 0;
static long long g_logEmitted = 0;
static long long g_logLastEmitted = 0;
// Custom route picker popup.
static HWND g_routeMenu = nullptr;
static int g_routeMenuHover = -1;
// Custom WireGuard config picker popup.
static HWND g_configMenu = nullptr;
static int g_configMenuHover = -1;
static int g_configMenuScroll = 0;
static int g_configMenuVisibleRows = 0;
static int g_configMenuWidth = 0;
static std::vector<WireGuardConfigEntry> g_configMenuItems;
// Routed block for each entry in g_configMenuItems (empty when the config does
// not advertise one). Filled once when the menu opens so painting stays cheap.
static std::vector<std::wstring> g_configMenuBlocks;
static std::atomic<bool> g_appRunning{false};
static HANDLE g_appProcess = nullptr;
static HANDLE g_appJob = nullptr;
static DWORD g_appPid = 0;
static std::wstring g_appPath;
// Non-zero while the desktop has exited but may be restarting itself (an
// in-place update quits with code 0 and relaunches). The tunnel and the PAC
// server stay up during this window.
static ULONGLONG g_appRestartDeadline = 0;
// Last successful app launch or manual/automatic IP change. The 1-second UI
// timer uses this to rotate the address on a fixed schedule.
static std::atomic<ULONGLONG> g_lastAddressChangeTick{0};
constexpr ULONGLONG kAutoRotateIntervalMs = 10ULL * 60ULL * 1000ULL;
static std::wstring g_openCodePath;   // explicit OpenCode.exe path (settings)
static std::wstring g_cliPath;        // detected OpenCode CLI, for the panel
// Desktop app (Electron UI) or the terminal CLI. The toolbar toggle only
// changes it while nothing is running.
static std::atomic<bool> g_cliMode{false};
static std::mutex g_appStateMutex;

static std::wstring GetEnv(const wchar_t* name);
static std::wstring ExeDirectory();
static std::wstring SettingsFile();
static std::string WideToUtf8(const std::wstring& text);
static std::wstring TrimSpaces(const std::wstring& text);
static bool FileExists(const std::wstring& path);
static void UpdateUiState(HWND hwnd);
static void UpdateRouteButtonText();
static void OnLogAppended();

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------
//
// Every activity line is timestamped, redacted, kept in memory for the panel,
// and appended to <exeDir>\log\latest.log by a single writer thread, so no
// caller ever blocks on disk. The previous session's log is archived first.
//
// Levels are TRACE, DEBUG, INFO, WARN, ERROR and FATAL. The file can use the
// legacy "YYYY-MM-DD HH:MM:SS.mmm  <marker> message" shape or the structured
// shape (ISO 8601 time, level, marker, session, thread, module.function). The
// panel always keeps the legacy shape, so the UI reads exactly as before.

enum LogLevel
{
    kLogTrace = 0,
    kLogDebug = 1,
    kLogInfo  = 2,
    kLogWarn  = 3,
    kLogError = 4,
    kLogFatal = 5,
    kLogOff   = 6
};

static const wchar_t* const kLogLevelNames[] = {
    L"TRACE", L"DEBUG", L"INFO", L"WARN", L"ERROR", L"FATAL", L"OFF"
};

static constexpr unsigned long long kLogRotateBytesDefault = 10ull * 1024ull * 1024ull;
static unsigned long long g_logRotateBytes = kLogRotateBytesDefault;
static bool g_logSelfTest = false;
static constexpr size_t kLogQueueLimit = 8192;
static constexpr size_t kLogPanelLimit = 4000;
static constexpr int kLogKeepArchives = 5;

// Effective levels. Resolved once at startup by ResolveLogging().
static std::atomic<int> g_logLevelFile{kLogDebug};
static std::atomic<int> g_logLevelPanel{kLogInfo};
static std::atomic<bool> g_logStructured{true};
static std::wstring g_logLevelSource = L"default";
static std::wstring g_logPanelSource = L"default";
static std::wstring g_cliLogLevel;
static std::wstring g_cliPanelLogLevel;
static std::wstring g_cliLogFormat;

// Correlation identifiers.
static std::wstring g_logSessionId;
static std::mutex g_logRunMutex;
static std::wstring g_logRunId;
static std::atomic<unsigned> g_logRunCounter{0};
static std::atomic<unsigned> g_logOpCounter{0};
static thread_local std::wstring t_logModule = L"launcher";
static thread_local std::wstring t_logOpId;

// Counters used by the heartbeat and the final summary.
static std::atomic<long long> g_logWarnCount{0};
static std::atomic<long long> g_logErrorCount{0};
static std::atomic<long long> g_logDropped{0};
static std::atomic<long long> g_logWritten{0};
static std::atomic<size_t> g_logQueueDepth{0};
static ULONGLONG g_logSessionStart = 0;
static std::wstring g_logArchivedPath;

// Run and phase timing for the final summary.
static std::mutex g_logPhaseMutex;
static std::map<std::wstring, unsigned long long> g_logPhaseMs;
static ULONGLONG g_logRunStart = 0;
static ULONGLONG g_logPhaseStart = 0;
static std::wstring g_logPhaseName;
static std::wstring g_logRunOutcome = L"(no run)";
static std::atomic<int> g_logRunExitCode{0};

// Heartbeat bookkeeping, filled by the WireGuard handshake loop.
static ULONGLONG g_heartbeatLast = 0;
static ULONGLONG g_lastHandshakeTick = 0;
static long long g_lastTxBytes = -1;
static long long g_lastRxBytes = -1;
static int g_heartbeatStalled = 0;
static std::atomic<long long> g_pacRequestCount{0};

struct LogRecord
{
    std::wstring fileLine;
    std::wstring panelLine;
    int level = kLogInfo;
    bool console = false;
};

struct ParsedLogLine
{
    wchar_t marker = L'-';
    std::wstring body;
};

static void LogShutdown();
static void LogSessionHeader();
static std::atomic<bool> g_logShutdown{false};

static std::wstring LogTimestamp()
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[48]{};
    swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds);
    return buf;
}

static std::wstring RedactSecrets(const std::wstring& text)
{
    std::wstring out = text;

    // scheme://user:pass@host  ->  scheme://***@host
    size_t pos = 0;
    while ((pos = out.find(L"://", pos)) != std::wstring::npos) {
        size_t start = pos + 3;
        size_t end = out.find_first_of(L"/ \t\r\n\"'", start);
        if (end == std::wstring::npos)
            end = out.size();
        size_t at = out.find(L'@', start);
        if (at != std::wstring::npos && at < end) {
            size_t colon = out.find(L':', start);
            if (colon != std::wstring::npos && colon < at) {
                out.replace(start, at - start, L"***");
                pos = start + 3;
                continue;
            }
        }
        pos = end;
    }

    static const wchar_t* keys[] = {
        L"PrivateKey", L"PresharedKey", L"password", L"Password",
        L"passwd", L"token", L"Token", L"secret", L"Secret",
        L"Proxy-Authorization"
    };
    for (const wchar_t* key : keys) {
        std::wstring needle(key);
        size_t search = 0;
        while ((search = out.find(needle, search)) != std::wstring::npos) {
            size_t p = search + needle.size();
            while (p < out.size() &&
                   (out[p] == L' ' || out[p] == L'\t' || out[p] == L'"' || out[p] == L'\''))
                ++p;
            if (p >= out.size() || (out[p] != L'=' && out[p] != L':')) {
                search += needle.size();
                continue;
            }
            ++p;
            while (p < out.size() &&
                   (out[p] == L' ' || out[p] == L'\t' || out[p] == L'"' || out[p] == L'\''))
                ++p;
            size_t valueEnd = out.find_first_of(L"\r\n\"'", p);
            if (valueEnd == std::wstring::npos)
                valueEnd = out.size();
            if (valueEnd > p) {
                out.replace(p, valueEnd - p, L"***");
                search = p + 3;
            }
            else {
                search += needle.size();
            }
        }
    }
    return out;
}

// Moves the previous session's log aside before a new one starts. The archive
// keeps the old file's last-write time in its name, so the log folder reads like
// a session history. Returns the archive path, or empty when there was nothing
// to archive (or the rename failed).
static std::wstring ArchivePreviousLogLocked(const std::wstring& dir)
{
    const wchar_t* names[] = { L"latest.log", L"latest.txt" };
    for (const wchar_t* name : names) {
        std::wstring path = dir + L"\\" + name;
        DWORD attr = GetFileAttributesW(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
            continue;

        FILETIME writeTime{};
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
            // An empty log carries no history; just replace it.
            if (info.nFileSizeHigh == 0 && info.nFileSizeLow == 0) {
                DeleteFileW(path.c_str());
                continue;
            }
            writeTime = info.ftLastWriteTime;
        }
        else {
            SYSTEMTIME now{};
            GetLocalTime(&now);
            SystemTimeToFileTime(&now, &writeTime);
        }

        FILETIME localWrite{};
        FileTimeToLocalFileTime(&writeTime, &localWrite);
        SYSTEMTIME st{};
        FileTimeToSystemTime(&localWrite, &st);
        wchar_t stamp[48]{};
        swprintf_s(stamp, L"%04u-%02u-%02u_%02u-%02u-%02u",
                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                   st.wSecond);

        std::wstring archive = dir + L"\\" + stamp + L".log";
        for (int suffix = 2;
             GetFileAttributesW(archive.c_str()) != INVALID_FILE_ATTRIBUTES;
             ++suffix) {
            archive = dir + L"\\" + stamp + L"-" +
                      std::to_wstring(suffix) + L".log";
        }

        if (MoveFileExW(path.c_str(), archive.c_str(), MOVEFILE_COPY_ALLOWED))
            return archive;
        return L"";
    }
    return L"";
}

// ---------------------------------------------------------------------------
// Log file, writer thread, rotation and fallback
// ---------------------------------------------------------------------------

static std::deque<LogRecord> g_logQueue;
static std::mutex g_logQueueMutex;
static std::condition_variable g_logQueueCv;
static std::thread g_logWriter;
static bool g_logStopRequested = false;
static ULONGLONG g_logRetryDeadline = 0;
static bool g_logFallbackLogged = false;
static unsigned long long g_logBytes = 0;
static std::once_flag g_logWriterOnce;
static std::mutex g_logCrashMutex;

static std::wstring LogDirectory()
{
    // Test hook: --self-test points this at a scratch folder.
    std::wstring override = GetEnv(L"LAUNCHER_LOG_DIR");
    if (!override.empty())
        return override;

    std::wstring dir = ExeDirectory();
    if (dir.empty())
        return L"";
    return dir + L"\\log";
}

static int LocalOffsetMinutes()
{
    SYSTEMTIME local{};
    SYSTEMTIME utc{};
    GetLocalTime(&local);
    GetSystemTime(&utc);

    FILETIME localFile{};
    FILETIME utcFile{};
    SystemTimeToFileTime(&local, &localFile);
    SystemTimeToFileTime(&utc, &utcFile);

    ULARGE_INTEGER localTicks{};
    ULARGE_INTEGER utcTicks{};
    localTicks.LowPart = localFile.dwLowDateTime;
    localTicks.HighPart = localFile.dwHighDateTime;
    utcTicks.LowPart = utcFile.dwLowDateTime;
    utcTicks.HighPart = utcFile.dwHighDateTime;

    long long diff = (long long)(localTicks.QuadPart - utcTicks.QuadPart);
    long long minutes = diff / 600000000LL;
    long long remainder = diff % 600000000LL;
    if (remainder >= 300000000LL)
        ++minutes;
    else if (remainder <= -300000000LL)
        --minutes;
    return (int)minutes;
}

static std::wstring IsoTimestamp()
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    int offset = LocalOffsetMinutes();
    int magnitude = offset < 0 ? -offset : offset;
    wchar_t buf[64]{};
    swprintf_s(buf, L"%04u-%02u-%02uT%02u:%02u:%02u.%03u%c%02d:%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds, offset < 0 ? L'-' : L'+',
               magnitude / 60, magnitude % 60);
    return buf;
}

static std::wstring MakeSessionId()
{
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    unsigned value = (unsigned)(counter.QuadPart ^ (counter.QuadPart >> 32)) ^
                     (GetCurrentProcessId() * 2654435761u);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%06x", value & 0xFFFFFFu);
    return buf;
}

static ParsedLogLine ParseLogLine(const std::wstring& text)
{
    ParsedLogLine parsed;
    size_t i = 0;
    while (i < text.size() && (text[i] == L' ' || text[i] == L'\t'))
        ++i;
    if (i < text.size()) {
        wchar_t c = text[i];
        if (c == L'>' || c == L'+' || c == L'!' || c == L'x' || c == L'|') {
            size_t j = i + 1;
            if (j < text.size() && text[j] == L' ')
                ++j;
            parsed.marker = c;
            parsed.body = text.substr(j);
            return parsed;
        }
        if (c == L'[') {
            parsed.marker = L'[';
            parsed.body = text;
            return parsed;
        }
    }
    parsed.marker = L'-';
    parsed.body = text;
    return parsed;
}

static int LevelForMarker(wchar_t marker)
{
    switch (marker) {
    case L'!': return kLogWarn;
    case L'x': return kLogError;
    case L'|': return kLogDebug;
    default:  return kLogInfo;
    }
}

static wchar_t MarkerForLevel(int level)
{
    switch (level) {
    case kLogTrace:
    case kLogDebug: return L'~';
    case kLogWarn:  return L'!';
    case kLogError:
    case kLogFatal: return L'x';
    default:        return L'>';
    }
}

static bool ConsoleAttached()
{
    static int cached = -1;
    if (cached < 0) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        cached = (out && out != INVALID_HANDLE_VALUE &&
                  GetConsoleMode(out, &mode)) ? 1 : 0;
    }
    return cached == 1;
}

static WORD LogLevelColor(int level)
{
    switch (level) {
    case kLogTrace: return FOREGROUND_BLUE | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    case kLogDebug: return FOREGROUND_INTENSITY;
    case kLogWarn:  return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    case kLogError:
    case kLogFatal: return FOREGROUND_RED | FOREGROUND_INTENSITY;
    default:        return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    }
}

static bool OpenLogFileLocked()
{
    std::wstring dir = LogDirectory();
    if (dir.empty())
        return false;

    CreateDirectoryW(dir.c_str(), nullptr);
    g_logPath = dir + L"\\latest.log";

    const bool firstOpen = !g_logFileReady;
    if (firstOpen) {
        g_logFileReady = true;
        g_logArchivedPath = ArchivePreviousLogLocked(dir);
    }

    g_logFile = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            firstOpen ? CREATE_ALWAYS : OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_logFile == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER size{};
    g_logBytes = GetFileSizeEx(g_logFile, &size)
                     ? (unsigned long long)size.QuadPart
                     : 0;

    // Preserved from the original logger: say where the previous session went.
    if (firstOpen && !g_logArchivedPath.empty()) {
        std::string note = WideToUtf8(LogTimestamp() +
                                      L"  Previous log archived as " +
                                      g_logArchivedPath + L"\r\n");
        DWORD written = 0;
        WriteFile(g_logFile, note.data(), (DWORD)note.size(), &written, nullptr);
        g_logBytes += written;
    }
    return true;
}

static void WriteLogFileRaw(const std::wstring& line)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;
    std::string utf8 = WideToUtf8(line + L"\r\n");
    DWORD written = 0;
    WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    g_logBytes += written;
}

static void PruneRotatedLogs(const std::wstring& dir)
{
    WIN32_FIND_DATAW data{};
    std::wstring pattern = dir + L"\\launcher-*.log";
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return;

    std::vector<std::wstring> names;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            names.push_back(data.cFileName);
    } while (FindNextFileW(find, &data));
    FindClose(find);

    std::sort(names.begin(), names.end());
    while ((int)names.size() > kLogKeepArchives) {
        std::wstring path = dir + L"\\" + names.front();
        DeleteFileW(path.c_str());
        names.erase(names.begin());
    }
}

static void RotateLogLocked()
{
    WriteLogFileRaw(LogTimestamp() + L"  > Log reached 10 MB; rotating.");
    if (g_logFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_logFile);
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }

    std::wstring dir = LogDirectory();
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[32]{};
    swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::wstring archive = dir + L"\\launcher-" + stamp + L".log";
    for (int suffix = 2;
         GetFileAttributesW(archive.c_str()) != INVALID_FILE_ATTRIBUTES;
         ++suffix) {
        archive = dir + L"\\launcher-" + stamp + L"-" +
                  std::to_wstring(suffix) + L".log";
    }

    MoveFileExW(g_logPath.c_str(), archive.c_str(), MOVEFILE_COPY_ALLOWED);
    if (OpenLogFileLocked())
        WriteLogFileRaw(LogTimestamp() + L"  > Log rotated to " + archive + L".");
    PruneRotatedLogs(dir);
}

static void EnqueueLogLocked(LogRecord&& record)
{
    if (g_logQueue.size() >= kLogQueueLimit) {
        bool evicted = false;
        if (record.level > kLogDebug) {
            for (auto it = g_logQueue.begin(); it != g_logQueue.end(); ++it) {
                if (it->level == kLogTrace) {
                    g_logQueue.erase(it);
                    evicted = true;
                    break;
                }
            }
            if (!evicted) {
                for (auto it = g_logQueue.begin(); it != g_logQueue.end(); ++it) {
                    if (it->level == kLogDebug) {
                        g_logQueue.erase(it);
                        evicted = true;
                        break;
                    }
                }
            }
        }
        if (!evicted) {
            g_logDropped.fetch_add(1);
            return;
        }
        g_logDropped.fetch_add(1);
    }
    g_logQueue.push_back(std::move(record));
    g_logQueueDepth.store(g_logQueue.size());
}

static void ReportLogFallback(DWORD error)
{
    if (g_logFallbackLogged)
        return;
    g_logFallbackLogged = true;

    std::wstring message = L"! Activity log is not writable (error " +
                           std::to_wstring(error) +
                           L"); falling back to the panel. Retrying every 30 s.";
    std::wstring line = LogTimestamp() + L"  " + message;

    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_logLines.push_back(line);
        ++g_logEmitted;
        if (g_logLines.size() > kLogPanelLimit)
            g_logLines.erase(g_logLines.begin(),
                             g_logLines.begin() + (g_logLines.size() - kLogPanelLimit));
    }
    if (ConsoleAttached()) {
        std::string utf8 = WideToUtf8(line + L"\r\n");
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8.data(),
                  (DWORD)utf8.size(), &written, nullptr);
    }
    if (g_main)
        PostMessageW(g_main, WM_APP_LOG, 0, 0);
}

static void TryOpenLogFile()
{
    if (g_logFile != INVALID_HANDLE_VALUE)
        return;
    if (OpenLogFileLocked()) {
        g_logFallbackLogged = false;
        g_logRetryDeadline = 0;
        WriteLogFileRaw(LogTimestamp() + L"  + Activity log is writable again.");
        return;
    }
    g_logRetryDeadline = GetTickCount64() + 30000;
    ReportLogFallback(GetLastError());
}

static void ConsoleWriteRecord(const LogRecord& record)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE)
        return;

    CONSOLE_SCREEN_BUFFER_INFO info{};
    const bool restore = GetConsoleScreenBufferInfo(out, &info) != 0;
    if (restore)
        SetConsoleTextAttribute(out, LogLevelColor(record.level));

    std::string utf8 = WideToUtf8(record.panelLine + L"\r\n");
    DWORD written = 0;
    WriteFile(out, utf8.data(), (DWORD)utf8.size(), &written, nullptr);

    if (restore)
        SetConsoleTextAttribute(out, info.wAttributes);
}

static void WriteLogRecord(const LogRecord& record)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;
    if (g_logBytes >= g_logRotateBytes)
        RotateLogLocked();
    if (g_logFile == INVALID_HANDLE_VALUE)
        return;

    std::string utf8 = WideToUtf8(record.fileLine + L"\r\n");
    DWORD written = 0;
    if (!WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr)) {
        DWORD error = GetLastError();
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
        g_logRetryDeadline = GetTickCount64() + 30000;
        ReportLogFallback(error);
        return;
    }
    g_logBytes += written;
    g_logWritten.fetch_add(1);
}

static void WriteLogBatch(std::deque<LogRecord>& batch)
{
    if (g_logFile == INVALID_HANDLE_VALUE)
        TryOpenLogFile();

    for (const LogRecord& record : batch) {
        if (record.console && ConsoleAttached())
            ConsoleWriteRecord(record);
        WriteLogRecord(record);
    }

    if (g_logFile != INVALID_HANDLE_VALUE)
        FlushFileBuffers(g_logFile);

    const long long dropped = g_logDropped.exchange(0);
    if (dropped > 0 && g_logFile != INVALID_HANDLE_VALUE) {
        WriteLogFileRaw(LogTimestamp() + L"  ! Log queue overflow: " +
                        std::to_wstring(dropped) + L" line(s) dropped.");
        FlushFileBuffers(g_logFile);
    }
}

static void LogWriterLoop()
{
    std::unique_lock<std::mutex> lock(g_logQueueMutex);
    for (;;) {
        if (g_logQueue.empty()) {
            if (g_logStopRequested)
                break;
            if (g_logRetryDeadline && GetTickCount64() >= g_logRetryDeadline) {
                lock.unlock();
                TryOpenLogFile();
                lock.lock();
                continue;
            }
            g_logQueueCv.wait_for(lock, std::chrono::milliseconds(250));
            continue;
        }

        std::deque<LogRecord> batch;
        batch.swap(g_logQueue);
        g_logQueueDepth.store(0);
        lock.unlock();
        WriteLogBatch(batch);
        lock.lock();
    }
}

static void StartLogWriter()
{
    std::call_once(g_logWriterOnce, []() {
        if (g_logSessionStart == 0)
            g_logSessionStart = GetTickCount64();
        if (g_logSessionId.empty())
            g_logSessionId = MakeSessionId();
        g_logWriter = std::thread(LogWriterLoop);
    });
}

static std::wstring FormatStructuredLine(int level, wchar_t marker,
                                         const std::wstring& body,
                                         const wchar_t* func)
{
    wchar_t tid[32]{};
    swprintf_s(tid, L"%lu", GetCurrentThreadId());

    std::wstring module = t_logModule.empty() ? L"launcher" : t_logModule;

    std::wstring line = IsoTimestamp();
    line += L" [";
    line += kLogLevelNames[level < 0 ? 0 : (level > kLogOff ? kLogOff : level)];
    line += L"] ";
    line += marker;
    line += L" [s=";
    line += g_logSessionId;
    line += L"] [tid=";
    line += tid;
    line += L"] [";
    line += module;
    line += L".";
    line += (func && *func) ? func : L"-";
    line += L"]";
    {
        std::lock_guard<std::mutex> lock(g_logRunMutex);
        if (!g_logRunId.empty()) {
            line += L" [run=";
            line += g_logRunId;
            line += L"]";
        }
    }
    if (!t_logOpId.empty()) {
        line += L" [op=";
        line += t_logOpId;
        line += L"]";
    }
    line += L" ";
    line += body;
    return line;
}

// Central emit. preserveFormat is true for the pre-existing EmitLog/EmitVerbose
// calls: their text already carries its own marker and must be written exactly
// as before. New calls pass the level and get the matching marker.
static void LogAt(int level, const wchar_t* func, const std::wstring& text,
                  bool preserveFormat)
{
    if (level < kLogTrace)
        level = kLogTrace;
    if (level > kLogOff)
        level = kLogOff;
    if (g_closing.load() && level < kLogFatal)
        return;
    if (g_logShutdown.load())
        return;

    StartLogWriter();

    const int fileLevel = g_logLevelFile.load();
    const bool toFile = fileLevel != kLogOff && level >= fileLevel;
    const bool toPanel = preserveFormat || level >= g_logLevelPanel.load();
    if (!toFile && !toPanel)
        return;

    const std::wstring redacted = RedactSecrets(text);

    ParsedLogLine parsed;
    std::wstring legacy;
    if (preserveFormat) {
        parsed = ParseLogLine(text);
        legacy = LogTimestamp() + L"  " + redacted;
    }
    else {
        parsed.marker = MarkerForLevel(level);
        parsed.body = redacted;
        legacy = LogTimestamp() + L"  " + std::wstring(1, parsed.marker) +
                 L" " + redacted;
    }

    if (level >= kLogError)
        g_logErrorCount.fetch_add(1);
    else if (level >= kLogWarn)
        g_logWarnCount.fetch_add(1);

    if (toPanel) {
        {
            std::lock_guard<std::mutex> lock(g_logMutex);
            g_logLines.push_back(legacy);
            ++g_logEmitted;
            if (g_logLines.size() > kLogPanelLimit)
                g_logLines.erase(g_logLines.begin(),
                                 g_logLines.begin() + (g_logLines.size() - kLogPanelLimit));
        }
        if (g_main)
            PostMessageW(g_main, WM_APP_LOG, 0, 0);
    }

    if (!toFile)
        return;

    LogRecord record;
    record.level = level;
    record.console = toFile;
    record.panelLine = legacy;
    record.fileLine = g_logStructured.load()
                          ? FormatStructuredLine(level, parsed.marker,
                                                 parsed.body, func)
                          : legacy;

    {
        std::lock_guard<std::mutex> lock(g_logQueueMutex);
        EnqueueLogLocked(std::move(record));
    }
    g_logQueueCv.notify_one();
}

static void LogMultiline(int level, const wchar_t* func, const std::wstring& text)
{
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find(L'\n', start);
        std::wstring line = text.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        LogAt(level, func, line, false);
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }
}

static void EmitLogImpl(const std::wstring& text, const wchar_t* func)
{
    const ParsedLogLine parsed = ParseLogLine(text);
    LogAt(LevelForMarker(parsed.marker), func, text, true);
}

#define EmitLog(msg) EmitLogImpl((msg), __FUNCTIONW__)

// Verbose lines explain every decision, command and state change. They are
// written to the same activity log and are on unless settings.ini disables them.
static void EmitVerboseImpl(const std::wstring& text, const wchar_t* func)
{
    if (!g_verbose.load())
        return;
    EmitLogImpl(text, func);
}

#define EmitVerbose(msg) EmitVerboseImpl((msg), __FUNCTIONW__)

#define LOG_TRACE(msg) LogAt(kLogTrace, __FUNCTIONW__, (msg), false)
#define LOG_DEBUG(msg) LogAt(kLogDebug, __FUNCTIONW__, (msg), false)
#define LOG_INFO(msg)  LogAt(kLogInfo, __FUNCTIONW__, (msg), false)
#define LOG_WARN(msg)  LogAt(kLogWarn, __FUNCTIONW__, (msg), false)
#define LOG_ERROR(msg) LogAt(kLogError, __FUNCTIONW__, (msg), false)
#define LOG_FATAL(msg) LogAt(kLogFatal, __FUNCTIONW__, (msg), false)


static void EmitBusy(bool busy)
{
    EmitVerbose(busy ? L"> Busy state: on." : L"> Busy state: off.");
    if (!g_main || g_closing.load())
        return;
    PostMessageW(g_main, WM_APP_BUSY, busy ? 1 : 0, 0);
}

static void EmitStatus(const std::wstring& text)
{
    if (!text.empty())
        EmitVerbose(L"> Status: " + text);
    if (!g_main || g_closing.load())
        return;
    auto* payload = new std::wstring(text);
    if (!PostMessageW(g_main, WM_APP_STATUS, 0, (LPARAM)payload))
        delete payload;
}

static void EmitIp(const std::wstring& text)
{
    EmitVerbose(text.empty() ? L"> Public IP: (cleared)"
                             : L"> Public IP: " + text);
    if (!g_main || g_closing.load())
        return;
    auto* payload = new std::wstring(text);
    if (!PostMessageW(g_main, WM_APP_IP, 0, (LPARAM)payload))
        delete payload;
}

// ---------------------------------------------------------------------------
// Log levels, correlation and diagnostics
// ---------------------------------------------------------------------------

static bool ParseLogLevelText(const std::wstring& text, int* level)
{
    if (text.empty())
        return false;
    if (_wcsicmp(text.c_str(), L"trace") == 0) { *level = kLogTrace; return true; }
    if (_wcsicmp(text.c_str(), L"debug") == 0) { *level = kLogDebug; return true; }
    if (_wcsicmp(text.c_str(), L"info") == 0)  { *level = kLogInfo;  return true; }
    if (_wcsicmp(text.c_str(), L"warn") == 0 ||
        _wcsicmp(text.c_str(), L"warning") == 0) { *level = kLogWarn; return true; }
    if (_wcsicmp(text.c_str(), L"error") == 0) { *level = kLogError; return true; }
    if (_wcsicmp(text.c_str(), L"fatal") == 0) { *level = kLogFatal; return true; }
    if (_wcsicmp(text.c_str(), L"off") == 0 ||
        _wcsicmp(text.c_str(), L"none") == 0)   { *level = kLogOff;   return true; }
    return false;
}

static std::wstring ReadIniString(const wchar_t* section, const wchar_t* key)
{
    std::wstring file = SettingsFile();
    if (file.empty())
        return L"";
    std::vector<wchar_t> buf(1024, L'\0');
    GetPrivateProfileStringW(section, key, L"", buf.data(), (DWORD)buf.size(),
                             file.c_str());
    return TrimSpaces(buf.data());
}

static void ParseLoggingArgs()
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        return;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg.rfind(L"--log-level=", 0) == 0)
            g_cliLogLevel = arg.substr(12);
        else if (arg == L"--log-level" && i + 1 < argc)
            g_cliLogLevel = argv[++i];
        else if (arg.rfind(L"--panel-log-level=", 0) == 0)
            g_cliPanelLogLevel = arg.substr(18);
        else if (arg == L"--panel-log-level" && i + 1 < argc)
            g_cliPanelLogLevel = argv[++i];
        else if (arg.rfind(L"--log-format=", 0) == 0)
            g_cliLogFormat = arg.substr(13);
        else if (arg == L"--log-format" && i + 1 < argc)
            g_cliLogFormat = argv[++i];
        else if (arg == L"--self-test")
            g_logSelfTest = true;
    }
    LocalFree(argv);
}

// Precedence for the file level: --log-level, LAUNCHER_LOG_LEVEL, settings
// [general] log_level, the existing verbose toggle, then the default.
static void ResolveLogging()
{
    int level = kLogDebug;
    std::wstring source = L"default (DEBUG)";

    if (ParseLogLevelText(g_cliLogLevel, &level)) {
        source = L"command line --log-level=" + g_cliLogLevel;
    }
    else {
        std::wstring env = TrimSpaces(GetEnv(L"LAUNCHER_LOG_LEVEL"));
        if (ParseLogLevelText(env, &level)) {
            source = L"environment LAUNCHER_LOG_LEVEL=" + env;
        }
        else {
            std::wstring ini = ReadIniString(L"general", L"log_level");
            if (ParseLogLevelText(ini, &level)) {
                source = L"settings [general] log_level=" + ini;
            }
            else if (g_verbose.load()) {
                level = kLogTrace;
                source = L"settings [general] verbose=true";
            }
        }
    }
    g_logLevelFile.store(level);
    g_logLevelSource = source;

    int panelLevel = kLogInfo;
    std::wstring panelSource = L"default (INFO)";
    if (ParseLogLevelText(g_cliPanelLogLevel, &panelLevel)) {
        panelSource = L"command line --panel-log-level=" + g_cliPanelLogLevel;
    }
    else {
        std::wstring ini = ReadIniString(L"general", L"panel_log_level");
        if (ParseLogLevelText(ini, &panelLevel)) {
            panelSource = L"settings [general] panel_log_level=" + ini;
        }
    }
    g_logLevelPanel.store(panelLevel);
    g_logPanelSource = panelSource;

    std::wstring format = g_cliLogFormat.empty()
                              ? ReadIniString(L"general", L"log_format")
                              : g_cliLogFormat;
    if (_wcsicmp(format.c_str(), L"legacy") == 0)
        g_logStructured.store(false);
    else
        g_logStructured.store(true);

    StartLogWriter();

    std::wstring rotateEnv = TrimSpaces(GetEnv(L"LAUNCHER_LOG_ROTATE_BYTES"));
    if (!rotateEnv.empty()) {
        unsigned long long value = _wcstoui64(rotateEnv.c_str(), nullptr, 10);
        if (value >= 1024)
            g_logRotateBytes = value;
    }

    EmitLog(L"> Log level: file=" + std::wstring(kLogLevelNames[level]) +
            L" (source: " + source + L"); panel=" +
            std::wstring(kLogLevelNames[panelLevel]) + L" (source: " +
            panelSource + L"); format=" +
            (g_logStructured.load() ? L"structured" : L"legacy") + L".");
}

static std::wstring NewOperationId(const wchar_t* prefix)
{
    wchar_t buf[32]{};
    swprintf_s(buf, L"%s-%u", prefix, ++g_logOpCounter);
    return buf;
}

struct LogModuleScope
{
    std::wstring previous;
    explicit LogModuleScope(const wchar_t* module) : previous(t_logModule)
    {
        t_logModule = module;
    }
    ~LogModuleScope() { t_logModule = previous; }
};

#define LOG_JOIN2(a, b) a##b
#define LOG_JOIN(a, b) LOG_JOIN2(a, b)
#define LOG_MODULE(name) LogModuleScope LOG_JOIN(_logModule_, __LINE__)(name)

struct LogOperationScope
{
    std::wstring id;
    std::wstring name;
    std::wstring previous;
    ULONGLONG start = 0;

    LogOperationScope(const wchar_t* opName, const wchar_t* func)
        : id(NewOperationId(L"op")), name(opName), previous(t_logOpId),
          start(GetTickCount64())
    {
        t_logOpId = id;
        LogAt(kLogDebug, func, L"begin " + name + L" (" + id + L")", false);
    }
    ~LogOperationScope()
    {
        LogAt(kLogDebug, L"~LogOperationScope",
              L"end " + name + L" (" + id + L") after " +
                  std::to_wstring(GetTickCount64() - start) + L" ms",
              false);
        t_logOpId = previous;
    }
};

#define LOG_OP(name) LogOperationScope LOG_JOIN(_logOp_, __LINE__)((name), __FUNCTIONW__)

static std::wstring LogBeginRun()
{
    const unsigned number = ++g_logRunCounter;
    wchar_t buf[32]{};
    swprintf_s(buf, L"r%u", number);

    {
        std::lock_guard<std::mutex> lock(g_logRunMutex);
        g_logRunId = buf;
    }
    g_logRunStart = GetTickCount64();
    g_logPhaseStart = g_logRunStart;
    g_logPhaseName = L"preflight";
    g_logRunOutcome = L"running";
    g_logRunExitCode.store(0);
    {
        std::lock_guard<std::mutex> lock(g_logPhaseMutex);
        g_logPhaseMs.clear();
    }
    LOG_INFO(L"Run " + std::wstring(buf) + L" started.");
    return buf;
}

static void LogEndRun(const std::wstring& outcome, int exitCode)
{
    g_logRunOutcome = outcome;
    g_logRunExitCode.store(exitCode);
    LOG_INFO(L"Run " + g_logRunId + L" finished: " +
             (outcome.empty() ? std::wstring(L"(no status)") : outcome) +
             L" (exit " + std::to_wstring(exitCode) + L").");
}

static void LogPhaseMark(const wchar_t* name)
{
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_logPhaseMutex);
    if (!g_logPhaseName.empty())
        g_logPhaseMs[g_logPhaseName] += now - g_logPhaseStart;
    g_logPhaseName = name;
    g_logPhaseStart = now;
}

static std::wstring FormatDuration(unsigned long long ms)
{
    wchar_t buf[64]{};
    if (ms < 1000)
        swprintf_s(buf, L"%llu ms", ms);
    else if (ms < 60000)
        swprintf_s(buf, L"%llu.%03llu s", ms / 1000, ms % 1000);
    else
        swprintf_s(buf, L"%llu m %llu.%03llu s", ms / 60000,
                   (ms % 60000) / 1000, ms % 1000);
    return buf;
}

static void LogFinalSummary(const wchar_t* reason, int exitCode)
{
    const ULONGLONG now = GetTickCount64();
    const unsigned long long runtime =
        (g_logSessionStart && now >= g_logSessionStart) ? now - g_logSessionStart : 0;

    std::wstring phases;
    {
        std::lock_guard<std::mutex> lock(g_logPhaseMutex);
        if (!g_logPhaseName.empty())
            g_logPhaseMs[g_logPhaseName] += now - g_logPhaseStart;
        for (const auto& entry : g_logPhaseMs) {
            if (!phases.empty())
                phases += L", ";
            phases += entry.first + L"=" + std::to_wstring(entry.second) + L" ms";
        }
    }

    unsigned long long logSize = 0;
    if (g_logFile != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(g_logFile, &size))
            logSize = (unsigned long long)size.QuadPart;
    }
    else {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!g_logPath.empty() &&
            GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &info))
            logSize = ((unsigned long long)info.nFileSizeHigh << 32) |
                      info.nFileSizeLow;
    }

    LogAt(kLogInfo, L"LogFinalSummary", L"===== Session summary =====", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Total runtime: " + FormatDuration(runtime) +
              L"; reason: " + reason + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Phases: " + (phases.empty() ? std::wstring(L"(none)") : phases) + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Lines: written=" + std::to_wstring(g_logWritten.load()) +
              L", warnings=" + std::to_wstring(g_logWarnCount.load()) +
              L", errors=" + std::to_wstring(g_logErrorCount.load()) +
              L", dropped=" + std::to_wstring(g_logDropped.load()) + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Run: " + (g_logRunId.empty() ? std::wstring(L"(none)") : g_logRunId) +
              L"; outcome: " + g_logRunOutcome + L"; exit code: " +
              std::to_wstring(exitCode) + L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Final status: " + (g_statusText.empty() ? std::wstring(L"(empty)") : g_statusText) +
              L".", false);
    LogAt(kLogInfo, L"LogFinalSummary",
          L"Log file: " + (g_logPath.empty() ? std::wstring(L"(unavailable)") : g_logPath) +
              L" (" + std::to_wstring(logSize) + L" bytes).", false);
    LogAt(kLogInfo, L"LogFinalSummary", L"===== End of session =====", false);
}

// Crash path: bypass the queue and write straight to the handle. Used by the
// unhandled-exception filter, where the writer thread may already be gone.
static void LogEmergencyLine(int level, const std::wstring& text, const wchar_t* func)
{
    std::lock_guard<std::mutex> lock(g_logCrashMutex);

    std::wstring legacy = LogTimestamp() + L"  " +
                          std::wstring(1, MarkerForLevel(level)) + L" " +
                          RedactSecrets(text);
    {
        std::lock_guard<std::mutex> panelLock(g_logMutex);
        g_logLines.push_back(legacy);
        ++g_logEmitted;
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        std::wstring line = g_logStructured.load()
                                ? FormatStructuredLine(level, MarkerForLevel(level),
                                                       RedactSecrets(text), func)
                                : legacy;
        std::string utf8 = WideToUtf8(line + L"\r\n");
        DWORD written = 0;
        WriteFile(g_logFile, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
        FlushFileBuffers(g_logFile);
    }
    if (ConsoleAttached()) {
        std::string utf8 = WideToUtf8(legacy + L"\r\n");
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8.data(),
                  (DWORD)utf8.size(), &written, nullptr);
    }
}

static void LogShutdown()
{
    static std::atomic<bool> done{false};
    bool expected = false;
    if (!done.compare_exchange_strong(expected, true))
        return;

    g_logShutdown.store(true);
    {
        std::lock_guard<std::mutex> lock(g_logQueueMutex);
        g_logStopRequested = true;
    }
    g_logQueueCv.notify_all();

    if (g_logWriter.joinable() &&
        g_logWriter.get_id() != std::this_thread::get_id())
        g_logWriter.join();

    if (g_logFile != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_logFile);
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
}

static LONG WINAPI LogUnhandledExceptionFilter(EXCEPTION_POINTERS* info)
{
    DWORD code = 0;
    void* address = nullptr;
    if (info && info->ExceptionRecord) {
        code = info->ExceptionRecord->ExceptionCode;
        address = info->ExceptionRecord->ExceptionAddress;
    }

    wchar_t buf[512]{};
    swprintf_s(buf, L"FATAL unhandled exception 0x%08lX at %p (thread %lu)",
               code, address, GetCurrentThreadId());
    LogEmergencyLine(kLogFatal, buf, L"LogUnhandledExceptionFilter");

    if (info && info->ExceptionRecord) {
        for (DWORD i = 0;
             i < info->ExceptionRecord->NumberParameters && i < 4; ++i) {
            wchar_t param[160]{};
            swprintf_s(param, L"FATAL exception parameter[%lu] = 0x%p", i,
                       (void*)info->ExceptionRecord->ExceptionInformation[i]);
            LogEmergencyLine(kLogFatal, param, L"LogUnhandledExceptionFilter");
        }
    }

    LogShutdown();
    return EXCEPTION_EXECUTE_HANDLER;
}

static void LogTerminateHandler()
{
    LogEmergencyLine(kLogFatal, L"FATAL std::terminate called; aborting.",
                     L"LogTerminateHandler");
    LogShutdown();
    std::abort();
}

// ---------------------------------------------------------------------------
// Built-in logging self-test (--self-test)
// ---------------------------------------------------------------------------
//
// Offline checks for the pieces that are easy to break: redaction, level
// parsing and marker mapping, log rotation and the unwritable-file fallback.
// It runs before any window or network work and exits with 0 (pass) or 1.

static int RunLoggingSelfTest()
{
    int failures = 0;
    std::wstring output;

    auto check = [&](const wchar_t* name, bool ok) {
        output += std::wstring(ok ? L"PASS  " : L"FAIL  ") + name + L"\r\n";
        if (!ok)
            ++failures;
    };

    // 1. Redaction (existing behaviour must be preserved).
    check(L"redact PrivateKey",
          RedactSecrets(L"PrivateKey = abc123") == L"PrivateKey = ***");
    check(L"redact URL credentials",
          RedactSecrets(L"http://user:pass@host/x") == L"http://***@host/x");
    check(L"redact token",
          RedactSecrets(L"token: s3cr3t") == L"token: ***");
    check(L"keep public key",
          RedactSecrets(L"PublicKey = hQONnUgvBENZlhPbhTJGi") ==
              L"PublicKey = hQONnUgvBENZlhPbhTJGi");

    // 2. Level resolution.
    int level = -1;
    check(L"parse trace", ParseLogLevelText(L"trace", &level) && level == kLogTrace);
    check(L"parse DEBUG", ParseLogLevelText(L"DEBUG", &level) && level == kLogDebug);
    check(L"parse warn", ParseLogLevelText(L"warn", &level) && level == kLogWarn);
    check(L"parse error", ParseLogLevelText(L"error", &level) && level == kLogError);
    check(L"parse off", ParseLogLevelText(L"off", &level) && level == kLogOff);
    check(L"reject unknown level", !ParseLogLevelText(L"chatty", &level));

    // 3. Marker mapping and legacy parsing.
    check(L"marker + is INFO", LevelForMarker(L'+') == kLogInfo);
    check(L"marker > is INFO", LevelForMarker(L'>') == kLogInfo);
    check(L"marker ! is WARN", LevelForMarker(L'!') == kLogWarn);
    check(L"marker x is ERROR", LevelForMarker(L'x') == kLogError);
    check(L"marker | is DEBUG", LevelForMarker(L'|') == kLogDebug);
    check(L"DEBUG marker is ~", MarkerForLevel(kLogDebug) == L'~');
    check(L"legacy config marker parsed",
          ParseLogLine(L"  | [Interface]").marker == L'|' &&
              ParseLogLine(L"  | [Interface]").body == L"[Interface]");
    check(L"plain line has no marker", ParseLogLine(L"OpenCode Launcher").marker == L'-');

    // 4. Timestamp shape.
    const std::wstring stamp = IsoTimestamp();
    check(L"ISO 8601 timestamp shape",
          stamp.size() >= 29 && stamp[4] == L'-' && stamp[10] == L'T' &&
              (stamp.find(L'+') != std::wstring::npos ||
               stamp.find(L'-', 11) != std::wstring::npos));

    // 5. Rotation, using a scratch directory.
    wchar_t tempRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempRoot);
    std::wstring dir = std::wstring(tempRoot) + L"opencode-launcher-selftest-" +
                       std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    SetEnvironmentVariableW(L"LAUNCHER_LOG_DIR", dir.c_str());

    g_logFileReady = false;
    g_logArchivedPath.clear();
    g_logRotateBytes = 64;
    g_logFallbackLogged = false;

    check(L"log file opens", OpenLogFileLocked() &&
                                 g_logFile != INVALID_HANDLE_VALUE);

    LogRecord record;
    record.level = kLogInfo;
    record.fileLine = L"self-test rotation payload that is longer than sixty-four bytes";
    WriteLogRecord(record);
    WriteLogRecord(record);

    {
        WIN32_FIND_DATAW data{};
        std::wstring pattern = dir + L"\\launcher-*.log";
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        bool found = find != INVALID_HANDLE_VALUE;
        if (found)
            FindClose(find);
        check(L"rotation creates launcher-*.log archive", found);
    }

    // Pruning keeps only the five newest rotation archives.
    for (int i = 0; i < 7; ++i) {
        wchar_t name[64]{};
        swprintf_s(name, L"\\launcher-%04d.log", i);
        std::wstring path = dir + name;
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }
    PruneRotatedLogs(dir);
    {
        int count = 0;
        WIN32_FIND_DATAW data{};
        std::wstring pattern = dir + L"\\launcher-*.log";
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    ++count;
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        check(L"rotation keeps at most five archives", count <= kLogKeepArchives);
    }

    // 6. Unwritable log file falls back instead of throwing.
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    std::wstring blocker = dir + L"\\blocker";
    HANDLE blockerFile = CreateFileW(blocker.c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (blockerFile != INVALID_HANDLE_VALUE)
        CloseHandle(blockerFile);

    g_logFileReady = true;      // skip the archive step on the retry
    g_logFallbackLogged = false;
    SetEnvironmentVariableW(L"LAUNCHER_LOG_DIR", (blocker + L"\\log").c_str());
    TryOpenLogFile();
    check(L"unwritable log falls back to the panel",
          g_logFallbackLogged && g_logFile == INVALID_HANDLE_VALUE);

    // Clean up.
    if (g_logFile != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logFile);
        g_logFile = INVALID_HANDLE_VALUE;
    }
    SetEnvironmentVariableW(L"LAUNCHER_LOG_DIR", nullptr);
    SetEnvironmentVariableW(L"LAUNCHER_LOG_ROTATE_BYTES", nullptr);
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);

    output += L"\r\n";
    output += failures == 0 ? L"RESULT: all logging self-tests passed\r\n"
                            : L"RESULT: " + std::to_wstring(failures) +
                                  L" logging self-test(s) failed\r\n";

    std::string utf8 = WideToUtf8(output);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out && out != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(out, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
    }
    return failures == 0 ? 0 : 1;
}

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

// ---------------------------------------------------------------------------
// Process execution
// ---------------------------------------------------------------------------

static bool RunCommand(const std::wstring& commandLine, DWORD* exitCode,
                       std::wstring* output, DWORD timeoutMs = 300000)
{
    if (exitCode) *exitCode = (DWORD)-1;
    if (output) output->clear();
    if (commandLine.empty())
        return false;

    EmitVerbose(L"> Exec (hidden, timeout " +
                (timeoutMs == 0 ? std::wstring(L"none")
                                : std::to_wstring(timeoutMs) + L" ms") +
                L"): " + commandLine);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        EmitVerbose(L"! Exec failed: could not create the stdout/stderr pipe for: " +
                    commandLine);
        return false;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = (nul != INVALID_HANDLE_VALUE) ? nul : GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    std::wstring mutableCmd = commandLine;
    BOOL created = CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    DWORD createError = created ? 0 : GetLastError();

    CloseHandle(writePipe);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!created) {
        EmitVerbose(L"! Exec failed (CreateProcess error " +
                    std::to_wstring(createError) + L"): " + commandLine);
        CloseHandle(readPipe);
        return false;
    }
    EmitVerbose(L"> Exec PID: " + std::to_wstring(pi.dwProcessId) + L".");

    std::string data;
    ULONGLONG start = GetTickCount64();
    bool timedOut = false;

    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr))
            break;

        if (available > 0) {
            char buf[8192];
            DWORD got = 0;
            DWORD want = available < sizeof(buf) ? available : (DWORD)sizeof(buf);
            if (!ReadFile(readPipe, buf, want, &got, nullptr) || got == 0)
                break;
            if (data.size() < 512 * 1024)
                data.append(buf, got);
            continue;
        }

        DWORD wait = WaitForSingleObject(pi.hProcess, 40);
        if (wait == WAIT_OBJECT_0) {
            for (;;) {
                DWORD left = 0;
                if (!PeekNamedPipe(readPipe, nullptr, 0, nullptr, &left, nullptr) || left == 0)
                    break;
                char buf[8192];
                DWORD got = 0;
                DWORD want = left < sizeof(buf) ? left : (DWORD)sizeof(buf);
                if (!ReadFile(readPipe, buf, want, &got, nullptr) || got == 0)
                    break;
                if (data.size() < 512 * 1024)
                    data.append(buf, got);
            }
            break;
        }

        if (timeoutMs != 0 && (GetTickCount64() - start) > timeoutMs) {
            EmitVerbose(L"! Exec timed out after " + std::to_wstring(timeoutMs) +
                        L" ms; terminating PID " + std::to_wstring(pi.dwProcessId) +
                        L": " + commandLine);
            TerminateProcess(pi.hProcess, (UINT)-1);
            WaitForSingleObject(pi.hProcess, 2000);
            timedOut = true;
            break;
        }
    }

    DWORD code = (DWORD)-1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (timedOut && code == STILL_ACTIVE)
        code = (DWORD)-1;

    CloseHandle(readPipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    EmitVerbose(L"> Exec exit: " + std::to_wstring(code) + L"; elapsed " +
                std::to_wstring(GetTickCount64() - start) + L" ms; output " +
                std::to_wstring(data.size()) + L" bytes" +
                (timedOut ? L" (timed out)" : L"") + L".");

    if (exitCode) *exitCode = code;
    if (output) *output = BytesToWide(data);
    return true;
}

static void EmitCommandOutput(const std::wstring& text)
{
    size_t start = 0;
    int shown = 0;
    bool truncated = false;

    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        std::wstring line = TrimLine(text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start));
        if (!line.empty()) {
            if (line.size() > 400)
                line = line.substr(0, 400) + L"...";
            if (shown < 60) {
                EmitLog(L"  " + line);
                ++shown;
            }
            else {
                truncated = true;
                break;
            }
        }
        if (end == std::wstring::npos)
            break;
        start = end + 1;
    }

    if (truncated)
        EmitLog(L"  ... output truncated");
}

// ---------------------------------------------------------------------------
// Tool discovery
// ---------------------------------------------------------------------------

static bool FindOpenCodeDesktopIn(const std::wstring& dir, std::wstring& found)
{
    if (dir.empty())
        return false;
    std::wstring candidate = dir + L"\\OpenCode.exe";
    if (FileExists(candidate)) {
        found = candidate;
        return true;
    }
    return false;
}

// The desktop app is an Electron build. Its installer places OpenCode.exe in
// %LOCALAPPDATA%\Programs\ai.opencode.desktop, but the other common layouts
// and an explicit settings.ini path are accepted too.
static std::wstring DetectOpenCodeDesktop()
{
    if (!g_openCodePath.empty() && FileExists(g_openCodePath))
        return g_openCodePath;

    std::wstring lad  = GetEnv(L"LOCALAPPDATA");
    std::wstring pf   = GetEnv(L"ProgramFiles");
    std::wstring pf86 = GetEnv(L"ProgramFiles(x86)");

    const std::wstring direct[] = {
        lad + L"\\Programs\\ai.opencode.desktop",
        lad + L"\\Programs\\opencode",
        lad + L"\\Programs\\OpenCode",
        pf + L"\\ai.opencode.desktop",
        pf86 + L"\\ai.opencode.desktop"
    };
    for (const std::wstring& dir : direct) {
        std::wstring found;
        if (FindOpenCodeDesktopIn(dir, found))
            return found;
    }

    if (!lad.empty()) {
        std::wstring pattern = lad + L"\\Programs\\*";
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    continue;
                if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
                    continue;
                std::wstring found;
                if (FindOpenCodeDesktopIn(lad + L"\\Programs\\" + data.cFileName, found)) {
                    FindClose(find);
                    return found;
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }

    const std::wstring roots[] = { pf, pf86 };
    for (const std::wstring& root : roots) {
        if (root.empty())
            continue;
        std::wstring pattern = root + L"\\*";
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                continue;
            if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
                continue;
            std::wstring found;
            if (FindOpenCodeDesktopIn(root + L"\\" + data.cFileName, found)) {
                FindClose(find);
                return found;
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }

    return L"";
}

static std::wstring ParentDirectory(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

static bool EndsWithNoCase(const std::wstring& text, const wchar_t* suffix)
{
    const size_t n = wcslen(suffix);
    return text.size() >= n &&
           _wcsicmp(text.c_str() + text.size() - n, suffix) == 0;
}

static std::wstring DetectNpm()
{
    std::wstring npm = FindOnPath(L"npm.cmd");
    if (!npm.empty())
        return npm;

    std::wstring pf = GetEnv(L"ProgramFiles");
    if (!pf.empty()) {
        npm = pf + L"\\nodejs\\npm.cmd";
        if (FileExists(npm))
            return npm;
    }
    return L"";
}

// The CLI may come from the portable winget package, a global npm install, the
// desktop app's bundled opencode-cli.exe, or a copy next to the launcher. The
// npm entry point is a .cmd shim, so prefer the real executable behind it.
static std::wstring DetectOpenCodeCli()
{
    std::wstring lad = GetEnv(L"LOCALAPPDATA");
    std::wstring appdata = GetEnv(L"APPDATA");

    std::wstring candidates[] = {
        FindOnPath(L"opencode.exe"),
        lad + L"\\Microsoft\\WinGet\\Links\\opencode.exe",
        appdata + L"\\npm\\node_modules\\@opencode\\cli\\bin\\opencode.exe",
    };
    for (const std::wstring& candidate : candidates) {
        if (FileExists(candidate))
            return candidate;
    }

    // The portable winget package is extracted under Packages\<id>_<source>
    // and only adds that folder to PATH. A launcher that is already running
    // keeps its old environment, so look in the package folder as well.
    if (!lad.empty()) {
        std::wstring packages = lad + L"\\Microsoft\\WinGet\\Packages";
        std::wstring pattern = packages + L"\\Anomaly.OpenCode_*";
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(pattern.c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                    continue;
                std::wstring candidate =
                    packages + L"\\" + data.cFileName + L"\\opencode.exe";
                if (FileExists(candidate)) {
                    FindClose(find);
                    return candidate;
                }
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }

    // The desktop app ships the same CLI used for its background service.
    std::wstring desktop = DetectOpenCodeDesktop();
    if (!desktop.empty()) {
        std::wstring bundled = ParentDirectory(desktop) +
                               L"\\resources\\opencode-cli.exe";
        if (FileExists(bundled))
            return bundled;
    }

    std::wstring exeDir = ExeDirectory();
    if (!exeDir.empty()) {
        const wchar_t* names[] = { L"opencode.exe", L"opencode-cli.exe" };
        for (const wchar_t* name : names) {
            std::wstring candidate = exeDir + L"\\" + name;
            if (FileExists(candidate))
                return candidate;
        }
    }

    // Last resort: the npm shim itself. The launcher starts .cmd files through
    // cmd.exe, so the terminal window still opens normally.
    std::wstring shim = appdata + L"\\npm\\opencode.cmd";
    if (FileExists(shim))
        return shim;

    return L"";
}

static std::wstring DetectWarp()
{
    std::wstring pf   = GetEnv(L"ProgramFiles");
    std::wstring pf86 = GetEnv(L"ProgramFiles(x86)");
    std::wstring lad  = GetEnv(L"LOCALAPPDATA");

    std::wstring candidates[] = {
        pf   + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe",
        pf86 + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe",
        lad  + L"\\Cloudflare\\Cloudflare WARP\\warp-cli.exe",
        lad  + L"\\Programs\\Cloudflare\\Cloudflare WARP\\warp-cli.exe"
    };

    for (const std::wstring& path : candidates) {
        if (FileExists(path))
            return path;
    }
    return FindOnPath(L"warp-cli.exe");
}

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
        text += L"  Â·  " + city + L", " + country;
    else if (!country.empty())
        text += L"  Â·  " + country;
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

// ---------------------------------------------------------------------------
// OpenCode Desktop process
// ---------------------------------------------------------------------------

static BOOL CALLBACK CloseAppWindowProc(HWND hwnd, LPARAM param)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != (DWORD)param || !IsWindowVisible(hwnd))
        return TRUE;

    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    if (_wcsicmp(cls, L"ConsoleWindowClass") == 0)
        return TRUE;

    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

static void RestoreDesktopCliVersion(const std::wstring& exe);
static void StopPacServer();

static void StopDesktopApp(bool graceful)
{
    if (!g_appProcess && !g_appRunning.load())
        return;

    const bool cli = g_cliMode.load();
    const wchar_t* appName = cli ? L"OpenCode CLI" : L"OpenCode Desktop";

    EmitVerbose(std::wstring(L"> Stopping ") + appName + L" (" +
                (graceful ? L"graceful" : L"forced") + L", PID " +
                std::to_wstring(g_appPid) + L")...");

    // The CLI owns a console hosted by the default terminal, not a window
    // owned by its own process, so there is nothing to close politely. The
    // job object terminates it (and the console) instead.
    if (!cli && graceful && g_appProcess && g_appPid) {
        EmitLog(L"> Closing OpenCode Desktop...");
        EnumWindows(CloseAppWindowProc, (LPARAM)g_appPid);
        if (WaitForSingleObject(g_appProcess, 8000) != WAIT_OBJECT_0)
            EmitLog(L"! OpenCode did not close in time; terminating it.");
    }

    if (g_appJob)
        TerminateJobObject(g_appJob, 0);

    if (g_appProcess) {
        WaitForSingleObject(g_appProcess, 2000);
        CloseHandle(g_appProcess);
        g_appProcess = nullptr;
    }
    if (g_appJob) {
        CloseHandle(g_appJob);
        g_appJob = nullptr;
    }

    std::wstring exePath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        exePath = g_appPath;
        g_appPath.clear();
    }
    g_appPid = 0;
    g_appRunning.store(false);

    StopPacServer();
    if (!cli && !exePath.empty())
        RestoreDesktopCliVersion(exePath);
    EmitVerbose(std::wstring(L"+ ") + appName + L" stopped and its job object closed.");
}

static bool QueryProcessImagePath(DWORD pid, std::wstring& path)
{
    path.clear();
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;

    std::vector<wchar_t> buffer(32768, L'\0');
    DWORD size = (DWORD)buffer.size();
    BOOL ok = QueryFullProcessImageNameW(process, 0, buffer.data(), &size);
    CloseHandle(process);

    if (!ok || size == 0)
        return false;
    path.assign(buffer.data(), size);
    return true;
}

// A desktop app that is already running cannot be retro-proxied, because it
// keeps the environment it was started with. Refuse instead of leaking.
//
// The desktop app and the separately installed OpenCode CLI are different
// programs. Both ship an executable named "OpenCode.exe"/"opencode.exe", so the
// image name alone is not enough: only the exact executable being launched
// counts here. The npm CLI must never be treated as the desktop app.
static bool FindRunningDesktopApp(const std::wstring& exe, DWORD* pidOut)
{
    if (exe.empty())
        return false;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;

    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == GetCurrentProcessId())
                continue;
            if (entry.th32ProcessID == g_appPid)
                continue;
            if (_wcsicmp(entry.szExeFile, L"OpenCode.exe") != 0)
                continue;

            std::wstring image;
            if (!QueryProcessImagePath(entry.th32ProcessID, image))
                continue;
            if (_wcsicmp(image.c_str(), exe.c_str()) != 0)
                continue;

            found = true;
            if (pidOut)
                *pidOut = entry.th32ProcessID;
            break;
        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return found;
}

struct DesktopWindowSearch
{
    const std::wstring* exe = nullptr;
    DWORD pid = 0;
};

static BOOL CALLBACK DesktopWindowProc(HWND hwnd, LPARAM param)
{
    auto* search = (DesktopWindowSearch*)param;
    if (!IsWindowVisible(hwnd))
        return TRUE;

    RECT bounds{};
    if (!GetWindowRect(hwnd, &bounds) || IsRectEmpty(&bounds))
        return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid)
        return TRUE;

    std::wstring image;
    if (!QueryProcessImagePath(pid, image))
        return TRUE;
    if (_wcsicmp(image.c_str(), search->exe->c_str()) != 0)
        return TRUE;

    search->pid = pid;
    return FALSE;
}

// Only the real app owns a visible top-level window: the --type=renderer and
// --type=utility children share the same image path and would look identical
// to a plain process-name scan.
static bool FindDesktopMainProcess(const std::wstring& exe, DWORD* pidOut)
{
    if (exe.empty())
        return false;

    DesktopWindowSearch search;
    search.exe = &exe;
    EnumWindows(DesktopWindowProc, (LPARAM)&search);
    if (!search.pid)
        return false;
    if (pidOut)
        *pidOut = search.pid;
    return true;
}

// ---------------------------------------------------------------------------
// Shared v2 background service
// ---------------------------------------------------------------------------
//
// OpenCode 2.x keeps one local background service per user and records it in
// %USERPROFILE%\.local\state\opencode\service.json. The desktop app and the
// separate OpenCode CLI both use that file. At startup the desktop compares the
// running service version with the version of its own bundled CLI and, on a
// mismatch, stops the service and spawns its own. Against a running CLI that
// turns into a kill/respawn fight on the same port, which the renderer reports
// as "Can't reach this server".
//
// Aligning the desktop's expected version with the already running service lets
// the desktop adopt it instead. The file is restored again when no service is
// running, so the desktop falls back to its bundled CLI.

static std::wstring ExtractJsonStringValue(const std::wstring& text, const wchar_t* key)
{
    std::wstring needle = L"\"" + std::wstring(key) + L"\"";
    size_t pos = text.find(needle);
    if (pos == std::wstring::npos)
        return L"";
    pos = text.find(L':', pos + needle.size());
    if (pos == std::wstring::npos)
        return L"";
    size_t open = text.find(L'"', pos + 1);
    if (open == std::wstring::npos)
        return L"";
    size_t close = text.find(L'"', open + 1);
    if (close == std::wstring::npos)
        return L"";
    return text.substr(open + 1, close - open - 1);
}

static long ExtractJsonIntValue(const std::wstring& text, const wchar_t* key)
{
    std::wstring needle = L"\"" + std::wstring(key) + L"\"";
    size_t pos = text.find(needle);
    if (pos == std::wstring::npos)
        return 0;
    pos = text.find(L':', pos + needle.size());
    if (pos == std::wstring::npos)
        return 0;
    return wcstol(text.c_str() + pos + 1, nullptr, 10);
}

static bool IsProcessAlive(DWORD pid)
{
    if (pid == 0)
        return false;
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, pid);
    if (!process)
        return false;

    DWORD code = 0;
    bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
                 GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return alive;
}

static std::wstring SharedServiceStateFile()
{
    std::wstring stateDir = GetEnv(L"XDG_STATE_HOME");
    if (stateDir.empty()) {
        std::wstring home = GetEnv(L"USERPROFILE");
        if (home.empty())
            return L"";
        stateDir = home + L"\\.local\\state";
    }
    return stateDir + L"\\opencode\\service.json";
}

// Returns the version of a live local background service, or an empty string
// when no service is currently running.
static std::wstring QueryLiveServiceVersion()
{
    std::wstring file = SharedServiceStateFile();
    if (file.empty())
        return L"";

    std::wstring text;
    if (!ReadTextFile(file, text))
        return L"";

    std::wstring version = ExtractJsonStringValue(text, L"version");
    long pid = ExtractJsonIntValue(text, L"pid");
    if (version.empty() || !IsProcessAlive((DWORD)pid))
        return L"";
    return version;
}

static std::wstring DesktopBundledCliVersion(const std::wstring& exe)
{
    DWORD dummy = 0;
    DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
    if (size == 0)
        return L"";

    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data()))
        return L"";

    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", (void**)&info, &length) || !info)
        return L"";

    wchar_t buf[64];
    swprintf_s(buf, L"%u.%u.%u",
               HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
               HIWORD(info->dwFileVersionLS));
    return buf;
}

static std::wstring DesktopCliVersionFile(const std::wstring& exe)
{
    size_t slash = exe.find_last_of(L"\\/");
    std::wstring dir = slash == std::wstring::npos ? L"" : exe.substr(0, slash);
    if (dir.empty())
        return L"";
    return dir + L"\\resources\\opencode-cli.version";
}

static void RestoreDesktopCliVersion(const std::wstring& exe)
{
    std::wstring file = DesktopCliVersionFile(exe);
    std::wstring builtin = DesktopBundledCliVersion(exe);
    if (file.empty() || builtin.empty())
        return;

    std::wstring current;
    ReadTextFile(file, current);
    current = TrimSpaces(current);
    if (_wcsicmp(current.c_str(), builtin.c_str()) == 0)
        return;

    if (WriteTextFile(file, builtin))
        EmitLog(L"> Restored the desktop's own background service version (" +
                builtin + L").");
}

// Must run before the desktop starts: the version is read during startup.
static void SyncDesktopServiceVersion(const std::wstring& exe)
{
    std::wstring file = DesktopCliVersionFile(exe);
    std::wstring builtin = DesktopBundledCliVersion(exe);
    if (file.empty() || builtin.empty()) {
        EmitVerbose(L"! Desktop background service version file is unavailable; "
                    L"leaving it untouched.");
        return;
    }

    std::wstring live = QueryLiveServiceVersion();
    std::wstring target = live.empty() ? builtin : live;
    EmitVerbose(L"> Desktop CLI version: bundled " + builtin +
                (live.empty() ? L"; no live service." : L"; live service " + live + L"."));

    std::wstring current;
    ReadTextFile(file, current);
    current = TrimSpaces(current);
    if (_wcsicmp(current.c_str(), target.c_str()) == 0) {
        EmitVerbose(L"+ Desktop background service version already matches " +
                    target + L".");
        return;
    }

    if (!WriteTextFile(file, target)) {
        EmitLog(L"! Could not update the desktop background service version.");
        return;
    }

    if (_wcsicmp(target.c_str(), builtin.c_str()) != 0)
        EmitLog(L"+ Sharing the running OpenCode CLI service (version " +
                target + L").");
    else
        EmitLog(L"> Desktop background service version set to " + target + L".");
}

// The desktop app forces "--proxy-bypass-list=<-loopback>" at startup, which
// overrides any bypass list passed on the command line and sends its own
// renderer-to-local-service traffic through the proxy. The proxy tunnel cannot
// reach loopback, which the app reports as "Can't reach this server".
//
// A PAC script avoids that: Chromium asks the PAC per URL and honours DIRECT
// for loopback, while the command-line bypass rules are irrelevant. The script
// is served from a tiny local HTTP server for the lifetime of the desktop app.
static SOCKET g_pacListen = INVALID_SOCKET;
static std::thread g_pacThread;
static std::atomic<bool> g_pacStop{false};
static std::wstring g_pacBody;
static int g_pacPort = 0;

static void StopPacServer();

static void PacServerLoop()
{
    while (!g_pacStop.load()) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(g_pacListen, &set);
        timeval timeout{};
        timeout.tv_usec = 200000;
        int ready = select(0, &set, nullptr, nullptr, &timeout);
        if (ready <= 0)
            continue;

        SOCKET client = accept(g_pacListen, nullptr, nullptr);
        if (client == INVALID_SOCKET)
            continue;

        char request[2048]{};
        int got = recv(client, request, sizeof(request) - 1, 0);
        if (got > 0) {
            g_pacRequestCount.fetch_add(1);
            std::string requestText(request, got);
            size_t lineEnd = requestText.find("\r\n");
            std::string requestLine = requestText.substr(
                0, lineEnd == std::string::npos ? requestText.size() : lineEnd);
            EmitVerbose(L"> PAC request: " + BytesToWide(requestLine));
            LOG_DEBUG(L"PAC request body: " + std::to_wstring(got) + L" bytes.");

            std::string body = WideToUtf8(g_pacBody);
            std::string response =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: application/x-ns-proxy-autoconfig\r\n"
                "Cache-Control: no-store\r\n"
                "Connection: close\r\n"
                "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
            send(client, response.data(), (int)response.size(), 0);
            EmitVerbose(L"+ PAC response: 200 OK, " +
                        std::to_wstring(response.size()) + L" bytes.");
        }
        shutdown(client, SD_BOTH);
        closesocket(client);
    }
}

static bool StartPacServer(const std::wstring& upstream)
{
    StopPacServer();

    g_pacBody =
        L"function FindProxyForURL(url, host) {\n"
        L"  if (host == \"127.0.0.1\" || host == \"localhost\" || host == \"::1\" ||\n"
        L"      host == \"[::1]\" || host == \"0.0.0.0\" || isPlainHostName(host) ||\n"
        L"      shExpMatch(host, \"127.*\") || shExpMatch(host, \"*.local\"))\n"
        L"    return \"DIRECT\";\n"
        L"  return \"PROXY " + upstream + L"\";\n"
        L"}\n";

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
        return false;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (bind(listener, (sockaddr*)&address, sizeof(address)) != 0 ||
        listen(listener, 8) != 0) {
        closesocket(listener);
        return false;
    }

    sockaddr_in bound{};
    int length = sizeof(bound);
    if (getsockname(listener, (sockaddr*)&bound, &length) != 0) {
        closesocket(listener);
        return false;
    }

    g_pacPort = ntohs(bound.sin_port);
    g_pacListen = listener;
    g_pacStop.store(false);
    g_pacThread = std::thread(PacServerLoop);
    EmitVerbose(L"+ PAC server listening on 127.0.0.1:" +
                std::to_wstring(g_pacPort) + L" (upstream http://" + upstream + L").");
    LOG_DEBUG(L"PAC body: " + std::to_wstring(g_pacBody.size()) +
              L" characters; upstream=" + upstream + L".");
    LogMultiline(kLogTrace, L"StartPacServer", g_pacBody);
    return true;
}

static void StopPacServer()
{
    const bool wasRunning = g_pacListen != INVALID_SOCKET || g_pacThread.joinable();
    if (wasRunning)
        EmitVerbose(L"> Stopping the PAC server (port " + std::to_wstring(g_pacPort) +
                    L")...");
    g_pacStop.store(true);
    if (g_pacListen != INVALID_SOCKET) {
        closesocket(g_pacListen);
        g_pacListen = INVALID_SOCKET;
    }
    if (g_pacThread.joinable())
        g_pacThread.join();
    g_pacPort = 0;
    if (wasRunning)
        EmitVerbose(L"+ PAC server stopped.");
}

static bool LaunchDesktopApp(const std::wstring& exe)
{
    // The desktop reads its expected background service version while it
    // starts, so align it with any already running CLI service first.
    SyncDesktopServiceVersion(exe);

    std::wstring proxy;
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        proxy = g_routeProxy;
    }
    EmitVerbose(proxy.empty()
                    ? L"! No local proxy is active; launching the desktop without proxy switches."
                    : L"> Desktop proxy: http://" + proxy);

    std::wstring command = L"\"" + exe + L"\"";

    // Chromium switches cover the renderer, the updater and all web content.
    // The environment block covers the Node main process and the bundled
    // opencode-cli service it spawns. Loopback stays direct so the renderer
    // can still talk to its local service.
    if (!proxy.empty()) {
        if (StartPacServer(proxy)) {
            command += L" --proxy-pac-url=\"http://127.0.0.1:" +
                       std::to_wstring(g_pacPort) + L"/proxy.pac\"";
            EmitVerbose(L"+ Desktop will use the PAC URL http://127.0.0.1:" +
                        std::to_wstring(g_pacPort) + L"/proxy.pac");
        }
        else {
            EmitLog(L"! Could not start the local bypass proxy; using the plain proxy switch.");
            command += L" --proxy-server=\"http://" + proxy + L"\"";
        }
    }

    std::vector<wchar_t> envBlock;
    if (!BuildEnvBlock(GetEnv(L"APPDATA"), envBlock)) {
        EmitLog(L"x Could not build the child process environment.");
        return false;
    }

    g_appJob = CreateJobObjectW(nullptr, nullptr);
    if (g_appJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_appJob, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
        EmitVerbose(L"+ Desktop job object created (kill on launcher close).");
    }
    else {
        EmitVerbose(L"! Could not create a job object for the desktop app.");
    }

    std::wstring workDir = exe;
    size_t slash = workDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        workDir.resize(slash);
    else
        workDir.clear();

    EmitLog(L"> Command: " + command);
    EmitLog(L"> Working directory: " + (workDir.empty() ? std::wstring(L"(default)") : workDir));
    EmitVerbose(L"> Desktop creation flags: CREATE_UNICODE_ENVIRONMENT; inherited handles: no; environment block: " +
                std::to_wstring(envBlock.size()) + L" UTF-16 code units.");

    STARTUPINFOW si{};
    si.cb = sizeof(si);

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,                             CREATE_UNICODE_ENVIRONMENT,
                             envBlock.data(), workDir.empty() ? nullptr : workDir.c_str(),
                             &si, &pi);
    if (!ok) {
        DWORD error = GetLastError();
        EmitLog(L"x Could not launch OpenCode Desktop (error " +
                std::to_wstring(error) + L").");
        if (g_appJob) {
            CloseHandle(g_appJob);
            g_appJob = nullptr;
        }
        StopPacServer();
        return false;
    }

    BOOL assignedToJob = g_appJob ? AssignProcessToJobObject(g_appJob, pi.hProcess) : FALSE;

    CloseHandle(pi.hThread);

    g_appProcess = pi.hProcess;
    g_appPid = pi.dwProcessId;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        g_appPath = exe;
    }
    g_appRunning.store(true);

    EmitLog(L"+ OpenCode Desktop launched.");
    EmitVerbose(L"> Desktop PID: " + std::to_wstring(pi.dwProcessId) +
                L"; job assignment: " + (assignedToJob ? L"yes" : L"no") + L".");
    if (!proxy.empty())
        EmitLog(L"  Proxy: http://" + proxy);

    // The desktop caches the version during startup. Put the install back to
    // its own bundled version afterwards so a later launch outside this
    // launcher still works.
    std::thread([exe]() {
        Sleep(15000);
        EmitVerbose(L"> Restoring the desktop's bundled background service version...");
        RestoreDesktopCliVersion(exe);
    }).detach();

    return true;
}

// Starts the terminal CLI in a new console. With Windows Terminal set as the
// default terminal, Windows hosts that console in a new terminal tab/window.
// The CLI gets the proxy through its environment only; Chromium switches are a
// desktop-app concept.
static bool LaunchCliApp(const std::wstring& exe)
{
    std::wstring proxy;
    {
        std::lock_guard<std::mutex> lock(g_routeMutex);
        proxy = g_routeProxy;
    }
    EmitVerbose(proxy.empty()
                    ? L"! No local proxy is active; launching the CLI without proxy variables."
                    : L"> CLI proxy: http://" + proxy);

    std::wstring command;
    if (EndsWithNoCase(exe, L".cmd") || EndsWithNoCase(exe, L".bat")) {
        // npm installs the CLI as a cmd shim. Running it directly would make
        // CreateProcess reject the file, so go through cmd.exe.
        std::wstring comspec = GetEnv(L"ComSpec");
        if (comspec.empty())
            comspec = L"cmd.exe";
        command = L"\"" + comspec + L"\" /d /s /c \"\"" + exe + L"\"\"";
    }
    else {
        command = L"\"" + exe + L"\"";
    }

    std::vector<wchar_t> envBlock;
    if (!BuildEnvBlock(GetEnv(L"APPDATA"), envBlock, ParentDirectory(exe))) {
        EmitLog(L"x Could not build the child process environment.");
        return false;
    }

    g_appJob = CreateJobObjectW(nullptr, nullptr);
    if (g_appJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_appJob, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
        EmitVerbose(L"+ CLI job object created (kill on launcher close).");
    }
    else {
        EmitVerbose(L"! Could not create a job object for the CLI.");
    }

    std::wstring workDir = GetEnv(L"USERPROFILE");
    if (workDir.empty())
        workDir = GetEnv(L"HOMEDRIVE") + GetEnv(L"HOMEPATH");

    EmitLog(L"> Command: " + command);
    EmitLog(L"> Working directory: " + (workDir.empty() ? std::wstring(L"(default)") : workDir));
    EmitVerbose(L"> CLI creation flags: CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT; "
                L"inherited handles: no; environment block: " +
                std::to_wstring(envBlock.size()) + L" UTF-16 code units.");

    STARTUPINFOW si{};
    si.cb = sizeof(si);

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                             CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT,
                             envBlock.data(), workDir.empty() ? nullptr : workDir.c_str(),
                             &si, &pi);
    if (!ok) {
        DWORD error = GetLastError();
        EmitLog(L"x Could not launch OpenCode CLI (error " +
                std::to_wstring(error) + L").");
        if (g_appJob) {
            CloseHandle(g_appJob);
            g_appJob = nullptr;
        }
        return false;
    }

    BOOL assignedToJob = g_appJob ? AssignProcessToJobObject(g_appJob, pi.hProcess) : FALSE;

    CloseHandle(pi.hThread);

    g_appProcess = pi.hProcess;
    g_appPid = pi.dwProcessId;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        g_appPath = exe;
    }
    g_appRunning.store(true);

    EmitLog(L"+ OpenCode CLI launched in a new terminal window.");
    EmitVerbose(L"> CLI PID: " + std::to_wstring(pi.dwProcessId) +
                L"; terminal: system default (new console); job assignment: " +
                (assignedToJob ? L"yes" : L"no") + L".");
    if (!proxy.empty())
        EmitLog(L"  Proxy: http://" + proxy);

    return true;
}

// Polled from the UI timer: notice the desktop app exiting so the toolbar and
// the panel can be updated.
static void AdoptRestartedDesktop(DWORD pid)
{
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, pid);
    if (!process)
        return;   // the next tick retries

    if (g_appProcess)
        CloseHandle(g_appProcess);
    g_appProcess = process;
    g_appPid = pid;
    g_appRestartDeadline = 0;

    EmitVerbose(L"> Desktop restarted itself (PID " + std::to_wstring(pid) +
                L"); keeping the tunnel and the PAC server up.");
    EmitLog(L"+ OpenCode Desktop restarted (update); the proxy stays up.");
    EmitStatus(L"Running.");
    if (g_main)
        UpdateUiState(g_main);
}

static void CheckDesktopAppState()
{
    if (!g_appRunning.load() || !g_appProcess)
        return;

    const bool ended = WaitForSingleObject(g_appProcess, 0) == WAIT_OBJECT_0;

    std::wstring appPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        appPath = g_appPath;
    }

    if (!ended) {
        if (g_appRestartDeadline) {
            g_appRestartDeadline = 0;
            EmitVerbose(L"> Desktop process is running again.");
        }
        return;
    }

    if (ended && g_cliMode.load()) {
        // The CLI has no embedded browser and never restarts itself; once the
        // terminal command exits, the run is over.
        DWORD code = 0;
        GetExitCodeProcess(g_appProcess, &code);
        CloseHandle(g_appProcess);
        g_appProcess = nullptr;

        if (g_appJob) {
            CloseHandle(g_appJob);
            g_appJob = nullptr;
        }
        g_appPid = 0;
        {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            g_appPath.clear();
        }
        g_appRunning.store(false);
        StopPacServer();

        std::wstring line = L"[OpenCode CLI exited";
        if (code)
            line += L" with code " + std::to_wstring(code);
        line += L"]  Press Start to launch it again.";
        EmitVerbose(L"> CLI process exited with code " +
                    std::to_wstring(code) + L".");
        EmitLog(L"");
        EmitLog(line);
        EmitStatus(L"OpenCode CLI exited. Press Start to launch it again.");

        if (g_main)
            UpdateUiState(g_main);
        return;
    }

    // The desktop quits with code 0 to install an update and immediately starts
    // a new process. Keep the tunnel and the PAC server alive across that
    // window, otherwise the relaunched app comes up pointing at a dead proxy.
    DWORD restartedPid = 0;
    if (FindDesktopMainProcess(appPath, &restartedPid) &&
        restartedPid != g_appPid) {
        AdoptRestartedDesktop(restartedPid);
        return;
    }

    if (!g_appRestartDeadline) {
        g_appRestartDeadline = GetTickCount64() + 15000;
        EmitVerbose(L"> Desktop process ended; waiting for it to restart...");
        return;
    }
    if (GetTickCount64() < g_appRestartDeadline)
        return;
    g_appRestartDeadline = 0;

    DWORD code = 0;
    GetExitCodeProcess(g_appProcess, &code);
    CloseHandle(g_appProcess);
    g_appProcess = nullptr;

    if (g_appJob) {
        CloseHandle(g_appJob);
        g_appJob = nullptr;
    }
    g_appPid = 0;
    std::wstring exitedPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        exitedPath = g_appPath;
        g_appPath.clear();
    }
    g_appRunning.store(false);

    StopPacServer();
    if (!exitedPath.empty())
        RestoreDesktopCliVersion(exitedPath);

    std::wstring line = L"[OpenCode Desktop exited";
    if (code)
        line += L" with code " + std::to_wstring(code);
    line += L"]  Press Start to launch it again.";
    EmitVerbose(L"> Desktop process exited with code " +
                std::to_wstring(code) + L".");
    EmitLog(L"");
    EmitLog(line);
    EmitStatus(L"OpenCode exited. Press Start to launch it again.");

    if (g_main)
        UpdateUiState(g_main);
}

// ---------------------------------------------------------------------------
// Heartbeat
// ---------------------------------------------------------------------------
//
// Runs on the existing one-second UI timer. Every 15 seconds while a run is
// active it writes a DEBUG snapshot so a stalled tunnel or a vanished child is
// visible in the log without reproducing anything.

static std::wstring ProcessStatText(DWORD pid)
{
    if (!pid)
        return L"n/a";

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ,
                                 FALSE, pid);
    if (!process)
        return L"gone";

    std::wstring text;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS*)&counters,
                             sizeof(counters)))
        text = L"rss=" + FormatBytes(counters.WorkingSetSize);

    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        ULARGE_INTEGER kernelTicks{};
        ULARGE_INTEGER userTicks{};
        kernelTicks.LowPart = kernel.dwLowDateTime;
        kernelTicks.HighPart = kernel.dwHighDateTime;
        userTicks.LowPart = user.dwLowDateTime;
        userTicks.HighPart = user.dwHighDateTime;
        if (!text.empty())
            text += L", ";
        text += L"cpu=" +
                FormatDuration((kernelTicks.QuadPart + userTicks.QuadPart) / 10000ULL);
    }

    CloseHandle(process);
    return text.empty() ? L"n/a" : text;
}

static void LogHeartbeatTick()
{
    const bool active = g_appRunning.load() || g_wireProxyRunning.load() ||
                        g_pacListen != INVALID_SOCKET;
    if (!active) {
        g_heartbeatLast = 0;
        g_heartbeatStalled = 0;
        return;
    }

    const ULONGLONG now = GetTickCount64();
    if (!g_heartbeatLast) {
        g_heartbeatLast = now;
        return;
    }
    if (now - g_heartbeatLast < 15000)
        return;

    const ULONGLONG interval = now - g_heartbeatLast;
    g_heartbeatLast = now;

    const long long handshakeAge = g_lastHandshakeTick
                                       ? (long long)(now - g_lastHandshakeTick)
                                       : -1;

    LOG_DEBUG(L"Heartbeat: uptime=" + FormatDuration(now) +
              L", interval=" + FormatDuration(interval) +
              L", wireproxy=" +
              (g_wireProxyRunning.load() ? std::wstring(L"alive") : std::wstring(L"stopped")) +
              L" (pid " + std::to_wstring(g_wireProxyPid) + L", " +
              ProcessStatText(g_wireProxyPid) + L")" +
              L", handshake_age=" +
              (handshakeAge < 0 ? std::wstring(L"never")
                                : FormatDuration((unsigned long long)handshakeAge)) +
              L", tx=" + (g_lastTxBytes < 0 ? std::wstring(L"?")
                                            : std::to_wstring(g_lastTxBytes)) +
              L", rx=" + (g_lastRxBytes < 0 ? std::wstring(L"?")
                                            : std::to_wstring(g_lastRxBytes)) +
              L", pac=" +
              (g_pacListen != INVALID_SOCKET
                   ? std::wstring(L"listening on ") + std::to_wstring(g_pacPort)
                   : std::wstring(L"stopped")) +
              L" (requests=" + std::to_wstring(g_pacRequestCount.load()) + L")" +
              L", app=" +
              (g_appRunning.load()
                   ? std::wstring(L"alive (pid ") + std::to_wstring(g_appPid) +
                         L", " + ProcessStatText(g_appPid) + L")"
                   : std::wstring(L"stopped")) +
              L", log_lines=" + std::to_wstring(g_logWritten.load()) +
              L", queue=" + std::to_wstring(g_logQueueDepth.load()) + L".");

    if (handshakeAge > 150000) {
        ++g_heartbeatStalled;
        if (g_heartbeatStalled >= 3)
            LOG_WARN(L"Heartbeat: WireGuard handshake is " +
                     FormatDuration((unsigned long long)handshakeAge) +
                     L" old and has not advanced for " +
                     std::to_wstring(g_heartbeatStalled) + L" beats.");
    }
    else {
        g_heartbeatStalled = 0;
    }

    if (g_appRunning.load() && g_appPid && !IsProcessAlive(g_appPid))
        LOG_WARN(L"Heartbeat: app process " + std::to_wstring(g_appPid) +
                 L" is gone without a logged exit.");
}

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

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

static std::wstring SettingsFile()
{
    std::wstring dir = ExeDirectory();
    if (dir.empty())
        return L"";
    return dir + L"\\settings.ini";
}

static const wchar_t* RouteSettingValue(int route)
{
    switch (route) {
    case kRouteWireGuardV4: return L"wireguard-ipv4";
    case kRouteWireGuardV6: return L"wireguard-ipv6";
    case kRouteWarpV4:      return L"cloudflare-ipv4";
    case kRouteWarpV6:      return L"cloudflare-ipv6";
    case kRouteByop:        return L"byop";
    default:                return L"wireguard-ipv6";
    }
}

static void SaveSettings()
{
    std::lock_guard<std::recursive_mutex> settingsLock(g_settingsMutex);
    std::wstring file = SettingsFile();
    if (file.empty())
        return;
    std::wstring exePath;
    std::wstring cliPath;
    {
        std::lock_guard<std::mutex> lock(g_appStateMutex);
        exePath = g_openCodePath;
        cliPath = g_cliPath;
    }
    if (!exePath.empty())
        WritePrivateProfileStringW(L"general", L"exePath", exePath.c_str(), file.c_str());
    if (!cliPath.empty())
        WritePrivateProfileStringW(L"general", L"cliPath", cliPath.c_str(), file.c_str());
    WritePrivateProfileStringW(L"general", L"app",
        g_cliMode.load() ? L"cli" : L"desktop", file.c_str());
    WritePrivateProfileStringW(L"general", L"route",
        RouteSettingValue(g_selectedRoute.load()), file.c_str());
    WritePrivateProfileStringW(L"general", L"verbose",
        g_verbose ? L"true" : L"false", file.c_str());
    if (!g_noProxyExtra.empty())
        WritePrivateProfileStringW(L"general", L"no_proxy",
            g_noProxyExtra.c_str(), file.c_str());
    if (!g_wireGuardConfig.empty())
        WritePrivateProfileStringW(L"wireguard", L"config", g_wireGuardConfig.c_str(), file.c_str());
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        WritePrivateProfileStringW(L"wireguard", L"select",
            g_wireGuardSelection.c_str(), file.c_str());
    }
    if (!g_wireGuardRandomize.empty())
        WritePrivateProfileStringW(L"wireguard", L"randomize", g_wireGuardRandomize.c_str(), file.c_str());
    WritePrivateProfileStringW(L"byop", L"proxy", g_byopProxy.c_str(), file.c_str());
    WritePrivateProfileStringW(L"byop", L"list", g_byopList.c_str(), file.c_str());
    EmitVerbose(L"> Settings saved to " + file +
                L": app=" + (g_cliMode.load() ? std::wstring(L"cli")
                                               : std::wstring(L"desktop")) +
                L"; route=" + RouteSettingValue(g_selectedRoute.load()) +
                L"; verbose=" + (g_verbose ? L"true" : L"false") +
                L"; select=" + WireGuardSelectionLabel() +
                L"; BYOP=" + (g_byopProxy.empty() ? L"list" : L"explicit proxy") +
                L".");
}

static void LoadSettings()
{
    std::lock_guard<std::recursive_mutex> settingsLock(g_settingsMutex);
    std::wstring file = SettingsFile();
    if (file.empty())
        return;

    std::vector<wchar_t> buf(32768, L'\0');
    GetPrivateProfileStringW(L"general", L"exePath", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring exePath = buf.data();
    if (!exePath.empty())
        g_openCodePath = exePath;

    GetPrivateProfileStringW(L"general", L"cliPath", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring cliPath = TrimSpaces(buf.data());
    if (!cliPath.empty())
        g_cliPath = cliPath;

    GetPrivateProfileStringW(L"general", L"app", L"desktop", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring app = TrimSpaces(buf.data());
    g_cliMode = (_wcsicmp(app.c_str(), L"cli") == 0);

    GetPrivateProfileStringW(L"general", L"route", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring route = TrimSpaces(buf.data());
    if (_wcsicmp(route.c_str(), L"cloudflare-ipv4") == 0)
        g_selectedRoute.store(kRouteWarpV4);
    else if (_wcsicmp(route.c_str(), L"cloudflare-ipv6") == 0 ||
             _wcsicmp(route.c_str(), L"cloudflare") == 0 ||
             _wcsicmp(route.c_str(), L"warp") == 0)
        g_selectedRoute.store(kRouteWarpV6);
    else if (_wcsicmp(route.c_str(), L"wireguard-ipv4") == 0)
        g_selectedRoute.store(kRouteWireGuardV4);
    else if (_wcsicmp(route.c_str(), L"wireguard-ipv6") == 0 ||
             _wcsicmp(route.c_str(), L"wireguard") == 0 ||
             _wcsicmp(route.c_str(), L"wg") == 0)
        g_selectedRoute.store(kRouteWireGuardV6);
    else if (_wcsicmp(route.c_str(), L"byop") == 0)
        g_selectedRoute.store(kRouteByop);

    GetPrivateProfileStringW(L"general", L"verbose", L"true", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    std::wstring verbose = TrimSpaces(buf.data());
    g_verbose = !(_wcsicmp(verbose.c_str(), L"false") == 0 ||
                  _wcsicmp(verbose.c_str(), L"0") == 0 ||
                  _wcsicmp(verbose.c_str(), L"off") == 0 ||
                  _wcsicmp(verbose.c_str(), L"no") == 0);

    GetPrivateProfileStringW(L"general", L"no_proxy", L"", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    g_noProxyExtra = TrimSpaces(buf.data());

    GetPrivateProfileStringW(L"wireguard", L"config", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring wgConfig = TrimSpaces(buf.data());
    if (!wgConfig.empty())
        g_wireGuardConfig = wgConfig;

    GetPrivateProfileStringW(L"wireguard", L"select", L"random", buf.data(),
                             (DWORD)buf.size(), file.c_str());
    std::wstring select = TrimSpaces(buf.data());
    {
        std::lock_guard<std::mutex> lock(g_wireGuardConfigMutex);
        g_wireGuardSelection = select.empty() ? L"random" : select;
        g_wireGuardActiveConfig.clear();
    }

    GetPrivateProfileStringW(L"wireguard", L"randomize", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    std::wstring randomize = TrimSpaces(buf.data());
    // A "PASTE_..." value is the placeholder written when no PostUp/PostDown
    // block was found. Keep it in the file for the user to edit, but do not
    // treat it as a block.
    if (!randomize.empty() && !IsWireGuardBlockPlaceholder(randomize))
        g_wireGuardRandomize = randomize;

    GetPrivateProfileStringW(L"byop", L"proxy", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    g_byopProxy = TrimSpaces(buf.data());

    GetPrivateProfileStringW(L"byop", L"list", L"", buf.data(), (DWORD)buf.size(), file.c_str());
    g_byopList = TrimSpaces(buf.data());

    // Resolved settings snapshot: value plus where it came from. This is what
    // makes "why did it pick that route?" answerable from the log alone.
    const bool fromFile = FileExists(file);
    LOG_DEBUG(L"Settings source: " +
              (fromFile ? file : std::wstring(L"(defaults, no settings.ini)")) + L".");
    LOG_DEBUG(L"Resolved settings: app=" +
              (g_cliMode.load() ? std::wstring(L"cli") : std::wstring(L"desktop")) +
              L", route=" +
              std::wstring(RouteSettingValue(g_selectedRoute.load())) + L", verbose=" +
              (g_verbose ? L"true" : L"false") + L", select=" +
              WireGuardSelectionLabel() + L", randomize=" +
              (g_wireGuardRandomize.empty() ? std::wstring(L"(none)")
                                            : g_wireGuardRandomize) +
              L", byop=" +
              (g_byopProxy.empty() ? (g_byopList.empty() ? L"list (default)" : L"list")
                                   : L"explicit proxy") +
              L", no_proxy_extra=" +
              (g_noProxyExtra.empty() ? std::wstring(L"(none)") : g_noProxyExtra) + L".");
    if (!fromFile)
        LOG_DEBUG(L"All settings came from built-in defaults.");
}

// The saved mode must describe the app that was really used. A stale app=cli
// from an older build should not override a desktop app that is already running
// (for example one started from the Start menu), and Desktop is the default when
// the CLI is not installed at all.
static void ReconcileSavedAppMode()
{
    if (!g_cliMode.load())
        return;

    const std::wstring desktop = DetectOpenCodeDesktop();
    const std::wstring cli = DetectOpenCodeCli();
    DWORD desktopPid = 0;
    const bool desktopRunning = !desktop.empty() &&
                                FindRunningDesktopApp(desktop, &desktopPid);
    const bool cliMissing = cli.empty();

    if (!desktopRunning && !(cliMissing && !desktop.empty()))
        return;

    g_cliMode.store(false);
    SaveSettings();
    EmitLog(desktopRunning
                ? L"> App mode: OpenCode Desktop is already running; "
                  L"the saved mode is now Desktop."
                : L"> App mode: the CLI is not installed; "
                  L"falling back to OpenCode Desktop.");
}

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
    StopDesktopApp(true);
    EmitLog(g_cliMode.load()
                ? L"> OpenCode CLI stopped. Press Start to run it again."
                : L"> OpenCode Desktop stopped. Press Start to run it again.");
    g_statusText = g_cliMode.load() ? L"OpenCode CLI stopped."
                                    : L"OpenCode Desktop stopped.";
    EmitVerbose(L"> Status: " + g_statusText);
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

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------

// Owner-drawn buttons get a hover state so they feel responsive. The hover
// flag lives on the window itself and is only used while painting.
static const wchar_t kHoverProp[] = L"OpenCodeLauncherHover";
static WNDPROC g_buttonOldProc = nullptr;

static LRESULT CALLBACK ButtonSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_MOUSEMOVE:
        if (!GetPropW(hwnd, kHoverProp)) {
            SetPropW(hwnd, kHoverProp, (HANDLE)1);
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        {
            TRACKMOUSEEVENT track{};
            track.cbSize = sizeof(track);
            track.dwFlags = TME_LEAVE;
            track.hwndTrack = hwnd;
            TrackMouseEvent(&track);
        }
        break;
    case WM_MOUSELEAVE:
        if (GetPropW(hwnd, kHoverProp)) {
            RemovePropW(hwnd, kHoverProp);
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        break;
    }
    return CallWindowProcW(g_buttonOldProc, hwnd, msg, wParam, lParam);
}

static void InstallButtonStyle(HWND button)
{
    if (!button)
        return;
    if (!g_buttonOldProc) {
        g_buttonOldProc = (WNDPROC)SetWindowLongPtrW(button, GWLP_WNDPROC,
                                                    (LONG_PTR)ButtonSubclassProc);
    } else {
        SetWindowLongPtrW(button, GWLP_WNDPROC, (LONG_PTR)ButtonSubclassProc);
    }
}

// Shared flat-button painting for the main toolbar and the import dialog.
static void PaintLauncherButton(const DRAWITEMSTRUCT& item, bool primary)
{
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool hover = !disabled &&
                       GetPropW(item.hwndItem, kHoverProp) != nullptr;

    COLORREF fill, border, text;
    if (disabled) {
        fill = RGB(19, 19, 19);
        border = RGB(34, 34, 34);
        text = RGB(96, 96, 96);
    }
    else if (primary) {
        fill = pressed ? RGB(48, 48, 48)
                       : hover ? RGB(64, 64, 64) : RGB(52, 52, 52);
        border = hover ? RGB(132, 132, 132) : RGB(104, 104, 104);
        text = RGB(245, 245, 245);
    }
    else {
        fill = pressed ? RGB(14, 14, 14)
                       : hover ? RGB(40, 40, 40) : RGB(25, 25, 25);
        border = hover ? RGB(84, 84, 84) : RGB(54, 54, 54);
        text = pressed ? RGB(210, 210, 210) : RGB(232, 232, 232);
    }

    RECT rc = item.rcItem;
    FillRect(item.hDC, &rc, g_bgBrush);

    // Sharp, square buttons: solid fill plus a one pixel outline.
    HBRUSH fillBrush = CreateSolidBrush(fill);
    FillRect(item.hDC, &rc, fillBrush);
    DeleteObject(fillBrush);

    HBRUSH borderBrush = CreateSolidBrush(border);
    FrameRect(item.hDC, &rc, borderBrush);
    DeleteObject(borderBrush);

    wchar_t label[128]{};
    GetWindowTextW(item.hwndItem, label, 128);

    RECT textRect = rc;
    if (pressed && !disabled)
        OffsetRect(&textRect, 0, Scale(1));

    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, text);
    HFONT font = (HFONT)SendMessageW(item.hwndItem, WM_GETFONT, 0, 0);
    HGDIOBJ oldFont = SelectObject(item.hDC, font);
    DrawTextW(item.hDC, label, -1, &textRect,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  DT_END_ELLIPSIS);
    SelectObject(item.hDC, oldFont);

    if (item.itemState & ODS_FOCUS) {
        RECT focus = rc;
        InflateRect(&focus, -Scale(3), -Scale(3));
        HBRUSH focusBrush = CreateSolidBrush(primary ? RGB(110, 110, 110)
                                                     : RGB(96, 96, 96));
        FrameRect(item.hDC, &focus, focusBrush);
        DeleteObject(focusBrush);
    }
}

// Opt the process into the Windows dark-mode visuals. The route picker is our
// own painted popup, but this still keeps the remaining native chrome dark.
// The uxtheme entry points are undocumented but stable since Windows 10 1809.
static void EnableDarkModeForProcess()
{
    HMODULE uxtheme = LoadLibraryW(L"uxtheme.dll");
    if (!uxtheme)
        return;

    using SetPreferredAppModeFn = int(WINAPI*)(int);
    auto setMode = (SetPreferredAppModeFn)GetProcAddress(
        uxtheme, MAKEINTRESOURCEA(135));
    if (setMode)
        setMode(2); // ForceDark

    using FlushMenuThemesFn = void(WINAPI*)();
    auto flush = (FlushMenuThemesFn)GetProcAddress(uxtheme, MAKEINTRESOURCEA(136));
    if (flush)
        flush();
}

// Dark window chrome comes from the DarkMode_Explorer theme; without it some
// native pieces stay light even in a dark app.
static void ApplyDarkControlTheme(HWND hwnd)
{
    if (!hwnd)
        return;

    HMODULE uxtheme = GetModuleHandleW(L"uxtheme.dll");
    if (!uxtheme)
        return;

    using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);
    auto allow = (AllowDarkModeForWindowFn)GetProcAddress(
        uxtheme, MAKEINTRESOURCEA(133));
    if (allow)
        allow(hwnd, TRUE);

    // Newer Windows 11 builds can propagate the dark theme to children (and
    // their non-client scrollbars) from one parent opt-in.
    using AllowDarkModeWithParentFn = BOOL(WINAPI*)(HWND, BOOL);
    auto allowWithParent = (AllowDarkModeWithParentFn)GetProcAddress(
        uxtheme, MAKEINTRESOURCEA(145));
    if (allowWithParent)
        allowWithParent(hwnd, TRUE);

    // Edit and combo controls use the CFD dark theme; other controls use the
    // Explorer dark theme. Sending WM_THEMECHANGED makes comctl32 reopen its
    // theme handle so the new theme is actually used.
    wchar_t className[64]{};
    GetClassNameW(hwnd, className, 64);
    const wchar_t* theme = L"DarkMode_Explorer";
    if (_wcsicmp(className, L"Edit") == 0 ||
        _wcsicmp(className, L"ComboBox") == 0)
        theme = L"DarkMode_CFD";

    SetWindowTheme(hwnd, theme, nullptr);
    SendMessageW(hwnd, WM_THEMECHANGED, 0, 0);
}

// Cached back buffer for the custom-painted panel. The activity log repaints on
// every wheel tick; drawing into an offscreen bitmap and blitting it in one go
// avoids the flicker and tearing of direct-to-screen painting.
static HDC g_backDc = nullptr;
static HBITMAP g_backBitmap = nullptr;
static HBITMAP g_backDefaultBitmap = nullptr;
static int g_backWidth = 0;
static int g_backHeight = 0;

static HDC AcquireBackBuffer(HDC reference, int width, int height)
{
    if (!reference || width <= 0 || height <= 0)
        return nullptr;
    if (!g_backDc)
        g_backDc = CreateCompatibleDC(reference);
    if (!g_backDc)
        return nullptr;

    if (g_backBitmap && g_backWidth == width && g_backHeight == height)
        return g_backDc;

    HBITMAP bitmap = CreateCompatibleBitmap(reference, width, height);
    if (!bitmap)
        return nullptr;

    HBITMAP previous = (HBITMAP)SelectObject(g_backDc, bitmap);
    if (g_backBitmap) {
        DeleteObject(g_backBitmap);
    }
    else {
        // Keep the DC's original 1x1 bitmap so it can be restored on shutdown.
        g_backDefaultBitmap = previous;
    }
    g_backBitmap = bitmap;
    g_backWidth = width;
    g_backHeight = height;
    return g_backDc;
}

static void ReleaseBackBuffer()
{
    if (!g_backDc)
        return;
    if (g_backBitmap) {
        if (g_backDefaultBitmap)
            SelectObject(g_backDc, g_backDefaultBitmap);
        DeleteObject(g_backBitmap);
        g_backBitmap = nullptr;
    }
    DeleteDC(g_backDc);
    g_backDc = nullptr;
    g_backWidth = 0;
    g_backHeight = 0;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE inst = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);

        g_start = CreateWindowExW(0, L"BUTTON", L"Start",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_START, inst, nullptr);
        g_changeIp = CreateWindowExW(0, L"BUTTON", L"Change IP",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_CHANGE_IP, inst, nullptr);
        g_stop = CreateWindowExW(0, L"BUTTON", L"Stop",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_STOP, inst, nullptr);
        g_routeButton = CreateWindowExW(0, L"BUTTON", L"Route: WireGuard IPv6",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_ROUTE, inst, nullptr);
        g_configButton = CreateWindowExW(0, L"BUTTON", L"Config: Random",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_CONFIG, inst, nullptr);
        g_appButton = CreateWindowExW(0, L"BUTTON", L"App: Desktop",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 10, 10, hwnd, (HMENU)ID_APP_MODE, inst, nullptr);

        // The activity console is painted directly on the panel, so there is no
        // child edit control to keep in sync with the log.

        UpdateRouteButtonText();
        UpdateConfigButtonText();
        UpdateAppButtonText();
        g_status = CreateWindowExW(0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX |
                SS_ENDELLIPSIS,
            0, 0, 10, 10, hwnd, nullptr, inst, nullptr);

        HWND buttons[] = { g_start, g_changeIp, g_stop, g_routeButton,
                           g_configButton, g_appButton };
        for (HWND button : buttons) {
            if (!button)
                continue;
            SendMessageW(button, WM_SETFONT, (WPARAM)g_buttonFont, TRUE);
            InstallButtonStyle(button);
        }
        if (g_status)
            SendMessageW(g_status, WM_SETFONT, (WPARAM)g_statusFont, TRUE);

        // Never keep the launcher above other windows: it behaves like a
        // normal desktop window even if something set WS_EX_TOPMOST earlier.
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

        LayoutChildren(hwnd);
        SetTimer(hwnd, 1, 1000, nullptr);
        return 0;
    }

    case WM_SIZE:
        CloseRouteMenu();
        CloseConfigMenu();
        LayoutChildren(hwnd);
        return 0;

    case WM_TIMER:
        if (wParam == 1) {
            CheckDesktopAppState();
            MaybeAutoRotate(hwnd);
            LogHeartbeatTick();
            return 0;
        }
        break;

    case WM_ERASEBKGND:
        // The double-buffered WM_PAINT below covers the whole surface in one
        // blit, so erasing first would only add a flash.
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);

        HDC target = AcquireBackBuffer(dc, rc.right, rc.bottom);
        if (!target)
            target = dc;
        FillRect(target, &rc, g_bgBrush);
        PaintPanel(target, g_panelRect);
        if (target != dc)
            BitBlt(dc, 0, 0, rc.right, rc.bottom, target, 0, 0, SRCCOPY);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, RGB(148, 148, 148));
        SetBkColor(dc, RGB(15, 15, 15));
        return (LRESULT)g_bgBrush;
    }

    case WM_MOUSEWHEEL:
        OnLogWheel(hwnd, wParam, lParam);
        return 0;

    case WM_LBUTTONDOWN:
        OnLogMouseDown(hwnd, lParam);
        return 0;

    case WM_MOUSEMOVE:
        OnLogMouseMove(hwnd, lParam);
        return 0;

    case WM_LBUTTONUP:
        OnLogMouseUp(hwnd);
        return 0;

    case WM_MOUSELEAVE:
        if (g_logScrollHover && !g_logScrollDrag) {
            g_logScrollHover = false;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;

    case WM_CAPTURECHANGED:
        if (g_logScrollDrag) {
            g_logScrollDrag = false;
            g_logScrollHover = false;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;

    case WM_DRAWITEM: {
        auto* item = (DRAWITEMSTRUCT*)lParam;
        if (!item)
            break;
        if (item->CtlID != ID_START && item->CtlID != ID_CHANGE_IP &&
            item->CtlID != ID_STOP && item->CtlID != ID_ROUTE &&
            item->CtlID != ID_CONFIG && item->CtlID != ID_APP_MODE)
            break;

        PaintLauncherButton(*item, item->CtlID == ID_START);
        return TRUE;
    }

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_START:
            if (HIWORD(wParam) == BN_CLICKED)
                OnStart(hwnd);
            return 0;
        case ID_CHANGE_IP:
            if (HIWORD(wParam) == BN_CLICKED)
                OnChangeIp(hwnd);
            return 0;
        case ID_STOP:
            if (HIWORD(wParam) == BN_CLICKED)
                OnStop(hwnd);
            return 0;
        case ID_ROUTE:
            if (HIWORD(wParam) == BN_CLICKED)
                OnRouteMenu(hwnd);
            return 0;
        case ID_CONFIG:
            if (HIWORD(wParam) == BN_CLICKED)
                OnConfigMenu(hwnd);
            return 0;
        case ID_APP_MODE:
            if (HIWORD(wParam) == BN_CLICKED)
                OnToggleAppMode(hwnd);
            return 0;
        }
        return 0;

    case WM_APP_BUSY:
        g_busy.store(wParam != 0);
        UpdateUiState(hwnd);
        return 0;

    case WM_APP_STATUS: {
        auto* text = (std::wstring*)lParam;
        if (text) {
            g_statusText = *text;
            delete text;
            if (g_status)
                SetWindowTextW(g_status, g_statusText.c_str());
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;
    }

    case WM_APP_IP: {
        auto* text = (std::wstring*)lParam;
        if (text) {
            g_ipText = *text;
            delete text;
            InvalidateRect(hwnd, &g_panelRect, FALSE);
        }
        return 0;
    }

    case WM_APP_LOG:
        OnLogAppended();
        return 0;

    case WM_APP_REFRESH:
        UpdateRouteButtonText();
        return 0;

    case WM_DPICHANGED: {
        CloseRouteMenu();
        CloseConfigMenu();
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        g_scale = FitScaleToMonitor((float)HIWORD(wParam) / 96.0f, monitor);
        BuildFonts();
        EmitVerbose(L"> DPI changed: " + std::to_wstring(HIWORD(wParam)) +
                    L" DPI; window scale " + std::to_wstring(g_scale) + L".");

        MONITORINFO info{};
        info.cbSize = sizeof(info);
        RECT work{};
        if (GetMonitorInfoW(monitor, &info))
            work = info.rcWork;
        else
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

        RECT windowRect{ 0, 0, (LONG)(kClientW * g_scale), (LONG)(kClientH * g_scale) };
        DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
        AdjustWindowRectEx(&windowRect, style, FALSE, 0);

        int w = windowRect.right - windowRect.left;
        int h = windowRect.bottom - windowRect.top;
        int x = work.left + ((work.right - work.left) - w) / 2;
        int y = work.top + ((work.bottom - work.top) - h) / 2;

        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        LayoutChildren(hwnd);
        return 0;
    }

    case WM_GETMINMAXINFO: {
        auto* info = (MINMAXINFO*)lParam;
        RECT size{ 0, 0, Scale(820), Scale(320) };
        DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
        AdjustWindowRectEx(&size, style, FALSE, 0);
        info->ptMinTrackSize.x = size.right - size.left;
        info->ptMinTrackSize.y = size.bottom - size.top;
        return 0;
    }

    case WM_CLOSE:
        CloseRouteMenu();
        CloseConfigMenu();
        EmitVerbose(L"> Close requested.");
        LOG_DEBUG(L"Close requested: busy=" +
                  std::wstring(g_busy.load() ? L"yes" : L"no") + L", app=" +
                  (g_cliMode.load() ? L"cli" : L"desktop") + L" " +
                  (g_appRunning.load() ? L"running" : L"stopped") + L".");
        if (g_busy.load() || g_appRunning.load()) {
            std::wstring running = g_cliMode.load()
                ? L"OpenCode CLI is still running. Close it and stop the tunnel?"
                : L"OpenCode Desktop is still running. Close it and stop the tunnel?";
            int answer = MessageBoxW(hwnd,
                g_appRunning.load() ? running.c_str()
                                    : L"Setup is still running. Close anyway?",
                L"OpenCode Launcher", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
            if (answer != IDYES) {
                EmitVerbose(L"> Close cancelled by the user.");
                LOG_DEBUG(L"Close confirmation declined; staying open.");
                return 0;
            }
            EmitVerbose(L"> Close confirmed by the user.");
            LOG_DEBUG(L"Close confirmation accepted; running the full cleanup path.");
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        CloseRouteMenu();
        CloseConfigMenu();
        KillTimer(hwnd, 1);
        // Closing the launcher disables the connection it started: the selected
        // app (desktop or CLI) is closed, the userspace WireGuard proxy is
        // killed, the BYOP relay is stopped and a managed WARP connection is
        // disconnected. Keep logging until the cleanup is done so the log
        // explains the shutdown too.
        EmitLog(L"");
        EmitLog(L"> Launcher closing; cleaning up...");
        LogPhaseMark(L"cleanup");
        EmitVerbose(std::wstring(L"> Cleanup state: app=") +
                    (g_cliMode.load() ? L"cli" : L"desktop") + L" " +
                    (g_appRunning.load() ? L"running" : L"not running") +
                    L"; wireproxy " + (g_wireProxyRunning.load() ? L"running" : L"stopped") +
                    L"; BYOP relay " + (g_byopRunning.load() ? L"running" : L"stopped") +
                    L"; managed WARP " + (g_warpManaged.load() ? L"on" : L"off") + L".");
        const ULONGLONG cleanupStart = GetTickCount64();
        StopDesktopApp(false);
        LOG_DEBUG(L"Cleanup: app stop finished in " +
                  FormatDuration(GetTickCount64() - cleanupStart) +
                  L"; running=" + (g_appRunning.load() ? L"yes" : L"no") + L".");
        const ULONGLONG proxyStopStart = GetTickCount64();
        StopWireGuardProxy();
        LOG_DEBUG(L"Cleanup: wireproxy stop finished in " +
                  FormatDuration(GetTickCount64() - proxyStopStart) +
                  L"; running=" + (g_wireProxyRunning.load() ? L"yes" : L"no") + L".");
        StopByopRelay();
        if (!g_wireProxyConfigPath.empty()) {
            const bool existed = FileExists(g_wireProxyConfigPath);
            DeleteFileW(g_wireProxyConfigPath.c_str());
            LOG_DEBUG(L"Cleanup: generated config " + g_wireProxyConfigPath +
                      L" existed=" + (existed ? L"yes" : L"no") + L", deleted=" +
                      (FileExists(g_wireProxyConfigPath) ? L"no" : L"yes") + L".");
            EmitVerbose(L"> Removed the generated wireproxy config.");
            g_wireProxyConfigPath.clear();
        }
        if (!g_wireProxyExtractedPath.empty()) {
            const bool existed = FileExists(g_wireProxyExtractedPath);
            DeleteFileW(g_wireProxyExtractedPath.c_str());
            LOG_DEBUG(L"Cleanup: extracted binary " + g_wireProxyExtractedPath +
                      L" existed=" + (existed ? L"yes" : L"no") + L", deleted=" +
                      (FileExists(g_wireProxyExtractedPath) ? L"no" : L"yes") + L".");
            EmitVerbose(L"> Removed the extracted wireproxy binary.");
            g_wireProxyExtractedPath.clear();
        }
        if (g_warpManaged.exchange(false)) {
            EmitLog(L"> Disconnecting Cloudflare WARP...");
            DisconnectWarp();
        }
        else {
            EmitVerbose(L"> No managed WARP session to disconnect.");
        }
        if (g_appRunning.load() || g_wireProxyRunning.load() ||
            g_pacListen != INVALID_SOCKET) {
            LOG_ERROR(L"Cleanup left components running: app=" +
                      std::wstring(g_appRunning.load() ? L"yes" : L"no") +
                      L", wireproxy=" + (g_wireProxyRunning.load() ? L"yes" : L"no") +
                      L", pac=" + (g_pacListen != INVALID_SOCKET ? L"listening" : L"stopped") +
                      L".");
        }
        else {
            LOG_DEBUG(L"Cleanup verified: no owned process, listening port or "
                      L"generated file remains.");
        }
        EmitVerbose(L"+ Cleanup complete; closing the activity log.");
        LogFinalSummary(L"launcher closed", 0);
        g_closing.store(true);
        LogShutdown();
        g_main = nullptr;
        g_status = nullptr;
        g_start = nullptr;
        g_changeIp = nullptr;
        g_stop = nullptr;
        g_routeButton = nullptr;
        g_configButton = nullptr;
        g_appButton = nullptr;
        ReleaseBackBuffer();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int APIENTRY wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int)
{
    EnableDarkModeForProcess();

    // A crash must still leave a trail: the handlers write straight to the log
    // handle and flush before the process goes away.
    SetUnhandledExceptionFilter(LogUnhandledExceptionFilter);
    std::set_terminate(LogTerminateHandler);
    ParseLoggingArgs();
    if (g_logSelfTest)
        return RunLoggingSelfTest();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Load the version 6 common controls declared by the application manifest
    // so the native controls in the import dialog use the modern dark theme.
    INITCOMMONCONTROLSEX commonControls{};
    commonControls.dwSize = sizeof(commonControls);
    commonControls.dwICC = ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&commonControls);

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // One launcher per desktop. Two instances would each own a tunnel and a
    // PAC server and would tear down the other's on close, which looks exactly
    // like the proxy dying at random.
    HANDLE singleInstance = CreateMutexW(
        nullptr, FALSE, L"Local\\OpenCodeLauncher.SingleInstance");
    if (singleInstance && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"OpenCodeLauncherWindow", nullptr);
        if (existing) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(singleInstance);
        CoUninitialize();
        WSACleanup();
        return 0;
    }

    LoadSettings();
    ResolveLogging();
    MigrateLegacyBlockState();
    ReconcileSavedAppMode();
    // Local file scan only: make the panel show the real app path immediately
    // instead of "Auto-detect" until the first Start.
    {
        std::wstring detected = g_cliMode.load() ? DetectOpenCodeCli()
                                                 : DetectOpenCodeDesktop();
        if (!detected.empty()) {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            if (g_cliMode.load())
                g_cliPath = detected;
            else
                g_openCodePath = detected;
        }
    }
    EnsureWireGuardConfigTemplate();
    g_scale = FitScaleToSystem();

    g_bgBrush = CreateSolidBrush(RGB(15, 15, 15));
    g_borderBrush = CreateSolidBrush(RGB(42, 42, 42));

    BuildFonts();
    g_icon = MakeAppIcon();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = g_icon;
    wc.hIconSm = g_icon;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"OpenCodeLauncherWindow";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT windowRect{ 0, 0, (LONG)(kClientW * g_scale), (LONG)(kClientH * g_scale) };
    AdjustWindowRectEx(&windowRect, style, FALSE, 0);

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int width = windowRect.right - windowRect.left;
    int height = windowRect.bottom - windowRect.top;
    int x = work.left + ((work.right - work.left) - width) / 2;
    int y = work.top + ((work.bottom - work.top) - height) / 2;

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"OpenCode Launcher", style,
                                x, y, width, height,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        if (g_icon) DestroyIcon(g_icon);
        if (g_buttonFont) DeleteObject(g_buttonFont);
        if (g_statusFont) DeleteObject(g_statusFont);
        if (g_titleFont) DeleteObject(g_titleFont);
        if (g_bodyFont) DeleteObject(g_bodyFont);
        if (g_labelFont) DeleteObject(g_labelFont);
        if (g_logFont) DeleteObject(g_logFont);
        if (g_markFont) DeleteObject(g_markFont);
        DeleteObject(g_bgBrush);
        DeleteObject(g_borderBrush);
        if (singleInstance) CloseHandle(singleInstance);
        CoUninitialize();
        WSACleanup();
        return 1;
    }

    g_main = hwnd;

    ApplyDarkControlTheme(hwnd);

    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark))))
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));

    EmitLog(L"OpenCode Launcher");
    EmitLog(L"OpenCode with five routes: Cloudflare IPv4/IPv6, WireGuard IPv4/IPv6, BYOP.");
    EmitLog(L"Change IP re-rolls the tunnel on the same local port, so the app never restarts.");
    EmitLog(L"Activity is written to log\\latest.log next to the executable.");
    EmitVerbose(L"> Launcher command line: " + std::wstring(GetCommandLineW()));
    EmitVerbose(L"> Launcher PID: " + std::to_wstring(GetCurrentProcessId()) +
                L"; elevated: " + (IsProcessElevated() ? L"yes" : L"no") + L".");
    EmitVerbose(L"> Working directory: " + CurrentDirectoryText());
    EmitVerbose(L"> Executable directory: " + ExeDirectory());
    EmitLog(L"> Settings file: " + SettingsFile());
    EmitLog(L"> Activity log: " + ExeDirectory() + L"\\log\\latest.log");
    EmitLog(L"> Used-/64 state: " + BlockStateFile(false));
    EmitLog(L"> Used-IP state: " + BlockStateFile(true));
    {
        std::vector<WireGuardConfigEntry> configs = ListWireGuardConfigs();
        EmitLog(L"> WireGuard config folder: " + WireGuardConfigDir());
        EmitLog(L"> WireGuard configs found: " +
                std::to_wstring(configs.size()) +
                (configs.empty() ? L" (add .conf files to the folder)" : L""));
        for (const WireGuardConfigEntry& entry : configs) {
            EmitVerbose(L"> WireGuard config file: " + entry.name +
                        (entry.usable ? L"" : L" (template, skipped by random selection)"));
        }
    }
    EmitLog(L"> Selected route: " + std::wstring(RouteName(g_selectedRoute.load())) +
            L", unique address per UTC day: always on");
    EmitVerbose(L"> Verbose logging: " + std::wstring(g_verbose ? L"on" : L"off") +
                L" ([general] verbose in settings.ini).");
    EmitVerbose(L"> Settings: " +
                (FileExists(SettingsFile()) ? SettingsFile() : std::wstring(L"(defaults, no settings.ini)")));
    EmitVerbose(L"> WireGuard config: " +
                (g_wireGuardConfig.empty() ? std::wstring(L"(auto-detect)")
                                           : g_wireGuardConfig) +
                L"; select: " + WireGuardSelectionLabel() +
                L"; randomize: " +
                (g_wireGuardRandomize.empty() ? std::wstring(L"(none)")
                                              : g_wireGuardRandomize) +
                L"; uniqueness: always on; BYOP: " +
                (g_byopProxy.empty() ? (g_byopList.empty() ? L"list (default)"
                                                           : L"list")
                                     : L"explicit proxy") + L".");
    {
        std::wstring envConfig = GetEnv(L"OPENCODE_WIREGUARD_CONFIG");
        if (!envConfig.empty())
            EmitVerbose(L"> OPENCODE_WIREGUARD_CONFIG override: " + envConfig);
    }
    {
        std::wstring exePath;
        std::wstring cliPath;
        {
            std::lock_guard<std::mutex> lock(g_appStateMutex);
            exePath = g_openCodePath;
            cliPath = g_cliPath;
        }
        EmitLog(L"> App mode: " +
                std::wstring(g_cliMode.load() ? L"OpenCode CLI" : L"OpenCode Desktop"));
        EmitVerbose(exePath.empty()
                        ? L"> Desktop path: not detected yet."
                        : L"> Desktop path: " + exePath);
        EmitVerbose(cliPath.empty()
                        ? L"> CLI path: not detected yet."
                        : L"> CLI path: " + cliPath);
    }
    EmitVerbose(L"> Window scale: " + std::to_wstring(g_scale) + L".");
    LogSessionHeader();
    EmitLog(L"");
    EmitLog(g_cliMode.load()
                ? L"Press Start to prepare the tunnel and launch the OpenCode CLI."
                : L"Press Start to prepare the tunnel and launch the desktop app.");

    g_statusText = g_cliMode.load()
        ? L"Ready. Press Start to launch the OpenCode CLI."
        : L"Ready. Press Start to launch OpenCode Desktop.";
    EmitVerbose(L"> Status: " + g_statusText);
    UpdateUiState(hwnd);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetFocus(g_start);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_closing.store(true);
    StopDesktopApp(false);
    StopWireGuardProxy();
    StopByopRelay();

    if (g_buttonFont) DeleteObject(g_buttonFont);
    if (g_statusFont) DeleteObject(g_statusFont);
    if (g_titleFont) DeleteObject(g_titleFont);
    if (g_bodyFont) DeleteObject(g_bodyFont);
    if (g_labelFont) DeleteObject(g_labelFont);
    if (g_logFont) DeleteObject(g_logFont);
    if (g_markFont) DeleteObject(g_markFont);
    DeleteObject(g_bgBrush);
    DeleteObject(g_borderBrush);
    if (g_icon) DestroyIcon(g_icon);

    if (!g_logShutdown.load()) {
        LogFinalSummary(L"message loop exited", (int)msg.wParam);
        LogShutdown();
    }

    if (singleInstance) CloseHandle(singleInstance);
    CoUninitialize();
    WSACleanup();
    return (int)msg.wParam;
}

