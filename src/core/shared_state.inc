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

