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


// --- Shared state -> src/core/shared_state.inc
#include "core/shared_state.inc"

// --- Logging -> src/logging/logging.inc
#include "logging/logging.inc"

// --- Log writer -> src/logging/log_writer.inc
#include "logging/log_writer.inc"

// --- Log levels -> src/logging/log_levels.inc
#include "logging/log_levels.inc"

// --- Self-test -> src/logging/self_test.inc
#include "logging/self_test.inc"

// --- Small helpers -> src/core/helpers.inc
#include "core/helpers.inc"

// --- Process execution -> src/core/process.inc
#include "core/process.inc"

// --- Tool discovery -> src/network/tool_discovery.inc
#include "network/tool_discovery.inc"

// --- WARP -> src/network/warp.inc
#include "network/warp.inc"

// --- Setup steps -> src/network/setup.inc
#include "network/setup.inc"

// --- WireGuard -> src/wireguard/wireguard.inc
#include "wireguard/wireguard.inc"

// --- Used-address tracking -> src/wireguard/used_addresses.inc
#include "wireguard/used_addresses.inc"

// --- Routed blocks -> src/wireguard/routed_blocks.inc
#include "wireguard/routed_blocks.inc"

// --- BYOP -> src/byop/byop.inc
#include "byop/byop.inc"

// --- Launching OpenCode -> src/app/launch.inc
#include "app/launch.inc"

// --- Desktop process -> src/app/desktop.inc
#include "app/desktop.inc"

// --- Service -> src/app/service.inc
#include "app/service.inc"

// --- Heartbeat -> src/app/heartbeat.inc
#include "app/heartbeat.inc"

// --- Pipeline -> src/app/pipeline.inc
#include "app/pipeline.inc"

// --- Settings -> src/settings/settings.inc
#include "settings/settings.inc"

// --- UI helpers -> src/ui/ui_helpers.inc
#include "ui/ui_helpers.inc"

// --- Window procedure -> src/ui/window_proc.inc
#include "ui/window_proc.inc"

// --- Entry point -> src/core/entry_point.inc
#include "core/entry_point.inc"

