#pragma once

/* Shared-memory contract between trayhost.exe and traybox.exe.
 * Keep this structure pointer-free and fixed-width: both processes may have
 * different bitness, and the mapping is a local, same-session IPC boundary. */
#include <windows.h>
#include <cstddef>
#include <cstdint>

namespace trayipc
{
constexpr wchar_t kMappingName[] = L"Local\\CabinetShell.TraySnapshot.v1";
constexpr wchar_t kMutexName[] = L"Local\\CabinetShell.TraySnapshotMutex.v1";
constexpr wchar_t kWindowClass[] = L"Shell_TrayWnd";
constexpr UINT kInvokeMessage = WM_APP + 0x351;
constexpr std::uint32_t kMagic = 0x43545259; /* 'YRTC' */
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kMaxIcons = 64;
constexpr int kIconWidth = 32;
constexpr int kIconHeight = 32;
constexpr std::size_t kPixelBytes = kIconWidth * kIconHeight * 4;

#pragma pack(push, 8)
struct Icon
{
    std::uint32_t token;
    std::uint64_t ownerWindow;
    std::uint32_t uid;
    std::uint32_t ownerPid;
    std::uint32_t flags;
    std::uint32_t version;
    std::uint32_t callbackMessage;
    std::uint32_t state;
    std::uint32_t stateMask;
    WCHAR tip[128];
    WCHAR infoTitle[64];
    WCHAR info[256];
    WCHAR executable[MAX_PATH];
    std::uint8_t rgba[kPixelBytes];
};

struct Snapshot
{
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t count;
    std::uint32_t focusedToken; /* NIM_SETFOCUS target; zero means none. */
    std::uint64_t generation;
    Icon icons[kMaxIcons];
};
#pragma pack(pop)

static_assert(sizeof(WCHAR) == 2, "tray IPC requires UTF-16 WCHAR");
static_assert(sizeof(std::uint32_t) == 4, "tray IPC requires 32-bit integers");
} // namespace trayipc
