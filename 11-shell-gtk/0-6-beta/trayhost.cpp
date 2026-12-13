/*
 * trayhost - Cabinet-Shell notification-area protocol host.
 *
 * Shell32 routes Shell_NotifyIcon requests to a top-level window named
 * "Shell_TrayWnd" using WM_COPYDATA.  This process provides that endpoint,
 * owns a normalized registry of notification icons, announces TaskbarCreated
 * after startup, and removes entries whose owner window/process has gone away.
 *
 * The notification-area renderer is intentionally separate: traybox.exe
 * reads the shared snapshot and displays the copied icon pixels.  User input
 * is routed back here so this process can dispatch the registered callbacks.
 * Balloon/toast presentation and icon-rectangle queries remain future work.
 *
 * Wire formats seen in the wild:
 *   - current Windows 10/11 SHELLTRAYDATA: packed 32-bit NOTIFYICONDATAW,
 *     even when the host process is 64-bit (964 bytes including the header);
 *   - older TRAYNOTIFYDATAW: signature + message + native NOTIFYICONDATAW;
 *   - the older cookie/message/NOTIFYICONDATA form is accepted as well.
 *
 * AppBar WM_COPYDATA (dwData == 0) and Shell_NotifyIconGetRect
 * (dwData == 3) are deliberately not claimed yet: both need real taskbar
 * geometry and must not be reported as successful until that exists.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "trayipc.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <utility>
#include <vector>

namespace
{

static_assert(sizeof(WCHAR) == 2, "tray wire format requires UTF-16 WCHAR");
static_assert(sizeof(DWORD) == 4, "tray wire format requires 32-bit DWORD");

template <typename T, size_t N>
constexpr size_t array_count(const T (&)[N]) noexcept
{
    return N;
}

constexpr wchar_t kWindowClass[] = L"Shell_TrayWnd";
constexpr wchar_t kMutexName[] = L"Local\\CabinetShell.TrayHost";
constexpr UINT_PTR kCleanupTimer = 1;
constexpr UINT_PTR kStartupBroadcastTimer = 2;
constexpr UINT kCleanupIntervalMs = 3000;
constexpr UINT kStartupBroadcastDelayMs = 350;
constexpr DWORD kTrayNotifySignature = 0x34753423;
constexpr DWORD kLegacyTrayCookie = 1;
constexpr DWORD kTrayCopyData = 1;
constexpr DWORD kAppBarCopyData = 0;
constexpr DWORD kIconRectCopyData = 3;
constexpr DWORD kMaxCopyDataBytes = 64 * 1024;

/* Packed SHELLTRAYDATA offsets used by current Windows 10/11 builds.
 * The wire NID uses 32-bit handles and is not a C++ NOTIFYICONDATAW layout
 * on a 64-bit build.  Keep these offsets explicit to avoid pointer-size and
 * compiler-padding mistakes. */
namespace wire32
{
    constexpr size_t kHeaderSize = 8;
    constexpr size_t kMessage = 4;
    constexpr size_t kCbSize = 8;
    constexpr size_t kHWnd = 12;
    constexpr size_t kUid = 16;
    constexpr size_t kFlags = 20;
    constexpr size_t kCallback = 24;
    constexpr size_t kIcon = 28;
    constexpr size_t kTip = 32;
    constexpr size_t kTipBytes = 128 * sizeof(WCHAR);
    constexpr size_t kState = 288;
    constexpr size_t kStateMask = 292;
    constexpr size_t kInfo = 296;
    constexpr size_t kInfoBytes = 256 * sizeof(WCHAR);
    constexpr size_t kVersion = 808;
    constexpr size_t kInfoTitle = 812;
    constexpr size_t kInfoTitleBytes = 64 * sizeof(WCHAR);
    constexpr size_t kInfoFlags = 940;
    constexpr size_t kGuid = 944;
    constexpr size_t kBalloonIcon = 960;
    constexpr size_t kFullPacketBytes = 964;
    constexpr size_t kMinimumNidBytes = 24; /* cbSize through hIcon */
}

struct TrayEntry
{
    NOTIFYICONDATAW nid{};
    DWORD ownerPid = 0;
    UINT version = 0;
    HICON ownedIcon = nullptr;
    HICON ownedBalloonIcon = nullptr;
    std::uint32_t token = 0;

    TrayEntry() = default;
    TrayEntry(const TrayEntry&) = delete;
    TrayEntry& operator=(const TrayEntry&) = delete;

    TrayEntry(TrayEntry&& other) noexcept
        : nid(other.nid), ownerPid(other.ownerPid), version(other.version),
          ownedIcon(other.ownedIcon), ownedBalloonIcon(other.ownedBalloonIcon),
          token(other.token)
    {
        if (ownedIcon)
            nid.hIcon = ownedIcon;
        if (ownedBalloonIcon)
            nid.hBalloonIcon = ownedBalloonIcon;
        other.ownedIcon = nullptr;
        other.ownedBalloonIcon = nullptr;
        other.token = 0;
        other.nid.hIcon = nullptr;
        other.nid.hBalloonIcon = nullptr;
    }

    TrayEntry& operator=(TrayEntry&& other) noexcept
    {
        if (this == &other)
            return *this;
        release_icons();
        nid = other.nid;
        ownerPid = other.ownerPid;
        version = other.version;
        ownedIcon = other.ownedIcon;
        ownedBalloonIcon = other.ownedBalloonIcon;
        token = other.token;
        if (ownedIcon)
            nid.hIcon = ownedIcon;
        if (ownedBalloonIcon)
            nid.hBalloonIcon = ownedBalloonIcon;
        other.ownedIcon = nullptr;
        other.ownedBalloonIcon = nullptr;
        other.token = 0;
        other.nid.hIcon = nullptr;
        other.nid.hBalloonIcon = nullptr;
        return *this;
    }

    ~TrayEntry() { release_icons(); }

    void release_icons()
    {
        if (ownedIcon)
        {
            DestroyIcon(ownedIcon);
            ownedIcon = nullptr;
        }
        if (ownedBalloonIcon)
        {
            DestroyIcon(ownedBalloonIcon);
            ownedBalloonIcon = nullptr;
        }
    }
};

void debug_log(const wchar_t* message)
{
    OutputDebugStringW(L"[Cabinet-Shell trayhost] ");
    OutputDebugStringW(message);
    OutputDebugStringW(L"\n");
}

DWORD read_u32(const BYTE* data, size_t offset)
{
    DWORD value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
}

bool has_bytes(size_t total, size_t offset, size_t bytes)
{
    return offset <= total && bytes <= total - offset;
}

void copy_wide_field(WCHAR* destination, size_t destinationChars,
                     const BYTE* source, size_t sourceBytes)
{
    if (!destination || destinationChars == 0)
        return;

    const size_t bytes = std::min(sourceBytes, destinationChars * sizeof(WCHAR));
    std::memset(destination, 0, destinationChars * sizeof(WCHAR));
    if (bytes)
        std::memcpy(destination, source, bytes);
    destination[destinationChars - 1] = L'\0';
}

bool parse_packed_shelldata(const BYTE* bytes, size_t length,
                            DWORD& message, NOTIFYICONDATAW& nid)
{
    if (!bytes || length < wire32::kHeaderSize + wire32::kMinimumNidBytes)
        return false;

    const DWORD header = read_u32(bytes, 0);
    if (header != kLegacyTrayCookie && header != kTrayNotifySignature)
        return false;

    message = read_u32(bytes, wire32::kMessage);
    const DWORD cbSize = read_u32(bytes, wire32::kCbSize);
    if (message > NIM_SETVERSION || cbSize < wire32::kMinimumNidBytes ||
        cbSize > wire32::kFullPacketBytes - wire32::kHeaderSize ||
        !has_bytes(length, wire32::kHeaderSize, cbSize))
        return false;

    std::memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = reinterpret_cast<HWND>(static_cast<UINT_PTR>(
        read_u32(bytes, wire32::kHWnd)));
    nid.uID = read_u32(bytes, wire32::kUid);
    nid.uFlags = read_u32(bytes, wire32::kFlags);
    nid.uCallbackMessage = read_u32(bytes, wire32::kCallback);
    nid.hIcon = reinterpret_cast<HICON>(static_cast<UINT_PTR>(
        read_u32(bytes, wire32::kIcon)));

    const size_t packetNidEnd = wire32::kHeaderSize + cbSize;
    if (message == NIM_SETVERSION &&
        !has_bytes(packetNidEnd, wire32::kVersion, sizeof(UINT)))
        return false;

    if (nid.uFlags & NIF_TIP)
    {
        /* Older NOTIFYICONDATA revisions had a shorter szTip.  Copy the
         * available UTF-16 prefix instead of assuming the modern 128 chars. */
        if (packetNidEnd <= wire32::kTip)
            return false;
        const size_t tipBytes = std::min(wire32::kTipBytes,
                                         packetNidEnd - wire32::kTip);
        if (tipBytes < sizeof(WCHAR))
            return false;
        copy_wide_field(nid.szTip, array_count(nid.szTip), bytes + wire32::kTip,
                        tipBytes);
    }

    if (nid.uFlags & NIF_STATE)
    {
        if (!has_bytes(packetNidEnd, wire32::kState, sizeof(DWORD) * 2))
            return false;
        nid.dwState = read_u32(bytes, wire32::kState);
        nid.dwStateMask = read_u32(bytes, wire32::kStateMask);
    }

    if (nid.uFlags & NIF_INFO)
    {
        if (!has_bytes(packetNidEnd, wire32::kInfoTitle, wire32::kInfoTitleBytes) ||
            !has_bytes(packetNidEnd, wire32::kInfo, wire32::kInfoBytes) ||
            !has_bytes(packetNidEnd, wire32::kInfoFlags, sizeof(DWORD)))
            return false;
        copy_wide_field(nid.szInfo, array_count(nid.szInfo), bytes + wire32::kInfo,
                        wire32::kInfoBytes);
        copy_wide_field(nid.szInfoTitle, array_count(nid.szInfoTitle),
                        bytes + wire32::kInfoTitle, wire32::kInfoTitleBytes);
        nid.dwInfoFlags = read_u32(bytes, wire32::kInfoFlags);
    }

    if (nid.uFlags & NIF_GUID)
    {
        if (!has_bytes(packetNidEnd, wire32::kGuid, sizeof(GUID)))
            return false;
        std::memcpy(&nid.guidItem, bytes + wire32::kGuid, sizeof(GUID));
    }

    if (has_bytes(packetNidEnd, wire32::kVersion, sizeof(UINT)))
        nid.uVersion = read_u32(bytes, wire32::kVersion);

    if (has_bytes(packetNidEnd, wire32::kBalloonIcon, sizeof(DWORD)))
        nid.hBalloonIcon = reinterpret_cast<HICON>(static_cast<UINT_PTR>(
            read_u32(bytes, wire32::kBalloonIcon)));

    nid.szTip[array_count(nid.szTip) - 1] = L'\0';
    nid.szInfo[array_count(nid.szInfo) - 1] = L'\0';
    nid.szInfoTitle[array_count(nid.szInfoTitle) - 1] = L'\0';
    return true;
}

bool parse_native_traynotifydata(const BYTE* bytes, size_t length,
                                 DWORD& message, NOTIFYICONDATAW& nid)
{
    constexpr size_t headerSize = sizeof(DWORD) * 2;
    constexpr size_t minimumSize = offsetof(NOTIFYICONDATAW, hIcon) + sizeof(HICON);
    if (!bytes || length < headerSize + minimumSize)
        return false;

    const DWORD signature = read_u32(bytes, 0);
    if (signature != kTrayNotifySignature && signature != kLegacyTrayCookie)
        return false;

    message = read_u32(bytes, sizeof(DWORD));
    if (message > NIM_SETVERSION)
        return false;

    const size_t suppliedSize = read_u32(bytes, headerSize);
    if (suppliedSize < minimumSize || suppliedSize > sizeof(NOTIFYICONDATAW) ||
        !has_bytes(length, headerSize, suppliedSize))
        return false;

    std::memset(&nid, 0, sizeof(nid));
    std::memcpy(&nid, bytes + headerSize, suppliedSize);
    if ((message == NIM_SETVERSION &&
         suppliedSize < offsetof(NOTIFYICONDATAW, uVersion) + sizeof(UINT)) ||
        ((nid.uFlags & NIF_TIP) &&
         suppliedSize < offsetof(NOTIFYICONDATAW, szTip) + sizeof(WCHAR)) ||
        ((nid.uFlags & NIF_STATE) &&
         suppliedSize < offsetof(NOTIFYICONDATAW, dwStateMask) + sizeof(DWORD)) ||
        ((nid.uFlags & NIF_INFO) &&
         suppliedSize < offsetof(NOTIFYICONDATAW, dwInfoFlags) + sizeof(DWORD)) ||
        ((nid.uFlags & NIF_GUID) &&
         suppliedSize < offsetof(NOTIFYICONDATAW, guidItem) + sizeof(GUID)))
        return false;

    nid.cbSize = sizeof(nid);
    nid.szTip[array_count(nid.szTip) - 1] = L'\0';
    nid.szInfo[array_count(nid.szInfo) - 1] = L'\0';
    nid.szInfoTitle[array_count(nid.szInfoTitle) - 1] = L'\0';
    return true;
}

bool same_identity(const TrayEntry& entry, const NOTIFYICONDATAW& nid)
{
    const bool guidKey = (nid.uFlags & NIF_GUID) != 0;
    const bool entryGuidKey = (entry.nid.uFlags & NIF_GUID) != 0;
    if (guidKey || entryGuidKey)
        return guidKey && entryGuidKey &&
               IsEqualGUID(entry.nid.guidItem, nid.guidItem);

    return entry.nid.hWnd == nid.hWnd && entry.nid.uID == nid.uID;
}

class TrayHost
{
public:
    int run()
    {
        mutex_ = CreateMutexW(nullptr, TRUE, kMutexName);
        if (!mutex_)
        {
            debug_log(L"Could not create the single-instance mutex.");
            return 1;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS)
        {
            debug_log(L"Another Cabinet-Shell trayhost instance is already running.");
            CloseHandle(mutex_);
            mutex_ = nullptr;
            return 0;
        }

        HWND existingTray = FindWindowW(kWindowClass, nullptr);
        if (existingTray)
        {
            DWORD existingPid = 0;
            GetWindowThreadProcessId(existingTray, &existingPid);
            if (existingPid != GetCurrentProcessId())
            {
                debug_log(L"Another Shell_TrayWnd is already present; leaving it untouched.");
                cleanup_mutex();
                return 0;
            }
        }

        nextToken_ = static_cast<std::uint32_t>(GetTickCount()) | 1u;
        instance_ = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &TrayHost::window_proc;
        wc.hInstance = instance_;
        wc.lpszClassName = kWindowClass;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));

        if (!RegisterClassExW(&wc))
        {
            /* If the class already exists in this process, its window proc is
             * not ours.  Do not silently create a window against that class. */
            debug_log(L"RegisterClassExW(Shell_TrayWnd) failed or the class is already registered in this process.");
            cleanup_mutex();
            return 1;
        }

        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        if (!taskbarCreated_)
        {
            debug_log(L"RegisterWindowMessageW(TaskbarCreated) failed.");
            UnregisterClassW(kWindowClass, instance_);
            cleanup_mutex();
            return 1;
        }

        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                kWindowClass, L"", WS_POPUP,
                                0, 0, 1, 1, nullptr, nullptr, instance_, this);
        if (!hwnd_)
        {
            debug_log(L"CreateWindowExW(Shell_TrayWnd) failed.");
            UnregisterClassW(kWindowClass, instance_);
            cleanup_mutex();
            return 1;
        }

        /* If the shell is launched elevated, allow non-elevated tray clients
         * to send the WM_COPYDATA registration message through UIPI. */
        if (!ChangeWindowMessageFilterEx(hwnd_, WM_COPYDATA, MSGFLT_ALLOW, nullptr))
            debug_log(L"Could not widen the WM_COPYDATA UIPI filter; elevated-client compatibility may be limited.");
        if (!ChangeWindowMessageFilterEx(hwnd_, trayipc::kInvokeMessage, MSGFLT_ALLOW, nullptr))
            debug_log(L"Could not widen the tray callback IPC message filter.");

        if (!initialize_snapshot())
            debug_log(L"Could not initialize traybox shared-memory channel; registrations will remain internal.");
        else
            publish_snapshot();

        if (!SetTimer(hwnd_, kCleanupTimer, kCleanupIntervalMs, nullptr))
            debug_log(L"Could not start the stale-registration cleanup timer.");
        if (!SetTimer(hwnd_, kStartupBroadcastTimer, kStartupBroadcastDelayMs, nullptr))
        {
            debug_log(L"Could not start the startup timer; broadcasting TaskbarCreated immediately.");
            if (taskbarCreated_)
                broadcast_taskbar_created();
        }

        debug_log(L"Shell_TrayWnd protocol endpoint is ready.");

        MSG message{};
        BOOL result = 0;
        while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0)
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        clear_entries();
        publish_snapshot();
        cleanup_snapshot();
        UnregisterClassW(kWindowClass, instance_);
        cleanup_mutex();
        return result == -1 ? 1 : static_cast<int>(message.wParam);
    }

private:
    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HANDLE mutex_ = nullptr;
    UINT taskbarCreated_ = 0;
    std::vector<TrayEntry> entries_;
    HANDLE snapshotMapping_ = nullptr;
    HANDLE snapshotMutex_ = nullptr;
    trayipc::Snapshot* snapshot_ = nullptr;
    std::uint32_t nextToken_ = 1;
    std::uint64_t generation_ = 0;
    std::uint32_t focusedToken_ = 0;

    struct BroadcastContext
    {
        HWND exclude;
        UINT message;
    };

    static BOOL CALLBACK broadcast_to_window(HWND window, LPARAM parameter)
    {
        auto* context = reinterpret_cast<BroadcastContext*>(parameter);
        if (context && window != context->exclude)
            SendNotifyMessageW(window, context->message, 0, 0);
        return TRUE;
    }

    void broadcast_taskbar_created()
    {
        /* HWND_BROADCAST would deliver the message back to this window too.
         * Enumerating top-level windows lets us exclude ourselves, preventing
         * our own startup notification from clearing registrations which
         * clients may already have re-added. */
        BroadcastContext context{hwnd_, taskbarCreated_};
        EnumWindows(&TrayHost::broadcast_to_window,
                    reinterpret_cast<LPARAM>(&context));
    }

    bool initialize_snapshot()
    {
        snapshotMapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
            PAGE_READWRITE, 0, static_cast<DWORD>(sizeof(trayipc::Snapshot)),
            trayipc::kMappingName);
        if (!snapshotMapping_)
            return false;
        snapshot_ = static_cast<trayipc::Snapshot*>(MapViewOfFile(
            snapshotMapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(trayipc::Snapshot)));
        if (!snapshot_)
            return false;
        snapshotMutex_ = CreateMutexW(nullptr, FALSE, trayipc::kMutexName);
        if (!snapshotMutex_)
            return false;
        return true;
    }

    void cleanup_snapshot()
    {
        if (snapshot_)
        {
            UnmapViewOfFile(snapshot_);
            snapshot_ = nullptr;
        }
        if (snapshotMapping_)
        {
            CloseHandle(snapshotMapping_);
            snapshotMapping_ = nullptr;
        }
        if (snapshotMutex_)
        {
            CloseHandle(snapshotMutex_);
            snapshotMutex_ = nullptr;
        }
    }

    static bool icon_to_rgba(HICON icon, std::uint8_t* output)
    {
        if (!output)
            return false;
        std::memset(output, 0, trayipc::kPixelBytes);
        if (!icon)
            return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = trayipc::kIconWidth;
        bmi.bmiHeader.biHeight = -trayipc::kIconHeight; /* top-down DIB */
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bitmap = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS,
                                           &bits, nullptr, 0);
        if (!bitmap || !bits)
        {
            if (bitmap) DeleteObject(bitmap);
            return false;
        }
        std::memset(bits, 0, trayipc::kPixelBytes);
        HDC dc = CreateCompatibleDC(nullptr);
        if (!dc)
        {
            DeleteObject(bitmap);
            return false;
        }
        HGDIOBJ old = SelectObject(dc, bitmap);
        const BOOL drawn = DrawIconEx(dc, 0, 0, icon, trayipc::kIconWidth,
                                      trayipc::kIconHeight, 0, nullptr, DI_NORMAL);
        if (drawn)
        {
            const auto* bgra = static_cast<const std::uint8_t*>(bits);
            for (std::size_t i = 0; i < trayipc::kPixelBytes; i += 4)
            {
                output[i + 0] = bgra[i + 2];
                output[i + 1] = bgra[i + 1];
                output[i + 2] = bgra[i + 0];
                output[i + 3] = bgra[i + 3];
            }
        }
        SelectObject(dc, old);
        DeleteDC(dc);
        DeleteObject(bitmap);
        return drawn != FALSE;
    }

    static void copy_process_path(DWORD pid, WCHAR* output, std::size_t capacity)
    {
        if (!output || capacity == 0)
            return;
        output[0] = L'\0';
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process)
            return;
        DWORD length = static_cast<DWORD>(capacity);
        if (!QueryFullProcessImageNameW(process, 0, output, &length))
            output[0] = L'\0';
        output[capacity - 1] = L'\0';
        CloseHandle(process);
    }

    void publish_snapshot()
    {
        if (!snapshot_ || !snapshotMutex_)
            return;
        const DWORD wait = WaitForSingleObject(snapshotMutex_, 1000);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
            return;

        std::memset(snapshot_, 0, sizeof(*snapshot_));
        snapshot_->magic = trayipc::kMagic;
        snapshot_->version = trayipc::kVersion;
        snapshot_->count = static_cast<std::uint32_t>(
            std::min(entries_.size(), trayipc::kMaxIcons));
        snapshot_->focusedToken = focusedToken_;
        snapshot_->generation = ++generation_;

        for (std::size_t i = 0; i < snapshot_->count; ++i)
        {
            const TrayEntry& source = entries_[i];
            trayipc::Icon& target = snapshot_->icons[i];
            target.token = source.token;
            target.ownerWindow = static_cast<std::uint64_t>(
                reinterpret_cast<UINT_PTR>(source.nid.hWnd));
            target.uid = source.nid.uID;
            target.ownerPid = source.ownerPid;
            target.flags = source.nid.uFlags;
            target.version = source.version;
            target.callbackMessage = source.nid.uCallbackMessage;
            target.state = source.nid.dwState;
            target.stateMask = source.nid.dwStateMask;
            std::wcsncpy(target.tip, source.nid.szTip,
                         array_count(target.tip) - 1);
            std::wcsncpy(target.infoTitle, source.nid.szInfoTitle,
                         array_count(target.infoTitle) - 1);
            std::wcsncpy(target.info, source.nid.szInfo,
                         array_count(target.info) - 1);
            copy_process_path(source.ownerPid, target.executable,
                              array_count(target.executable));
            icon_to_rgba(source.ownedIcon ? source.ownedIcon : source.nid.hIcon,
                         target.rgba);
        }

        ReleaseMutex(snapshotMutex_);
    }

    void cleanup_mutex()
    {
        if (mutex_)
        {
            ReleaseMutex(mutex_);
            CloseHandle(mutex_);
            mutex_ = nullptr;
        }
    }

    void clear_entries()
    {
        entries_.clear(); /* TrayEntry releases copied HICON handles. */
        focusedToken_ = 0;
    }

    std::vector<TrayEntry>::iterator find_entry(const NOTIFYICONDATAW& nid)
    {
        return std::find_if(entries_.begin(), entries_.end(),
            [&nid](const TrayEntry& entry) { return same_identity(entry, nid); });
    }

    bool apply_notification(DWORD command, const NOTIFYICONDATAW& nid)
    {
        auto it = find_entry(nid);
        switch (command)
        {
        case NIM_ADD:
        {
            if (!nid.hWnd || !IsWindow(nid.hWnd))
                return false;

            DWORD pid = 0;
            GetWindowThreadProcessId(nid.hWnd, &pid);
            if (!pid)
                return false;

            TrayEntry entry;
            entry.nid = nid;
            entry.ownerPid = pid;
            entry.token = nextToken_++;
            if (nextToken_ == 0) nextToken_ = 1;
            entry.version = 0;
            entry.nid.uVersion = 0;
            /* Never expose caller-owned handles through the registry.  Only
             * copied icons below are valid after Shell_NotifyIcon returns. */
            entry.nid.hIcon = nullptr;
            entry.nid.hBalloonIcon = nullptr;

            if ((nid.uFlags & NIF_ICON) && nid.hIcon)
            {
                entry.ownedIcon = CopyIcon(nid.hIcon);
                if (!entry.ownedIcon)
                    return false;
                entry.nid.hIcon = entry.ownedIcon;
            }
            if ((nid.uFlags & NIF_INFO) && nid.hBalloonIcon)
            {
                entry.ownedBalloonIcon = CopyIcon(nid.hBalloonIcon);
                if (!entry.ownedBalloonIcon)
                    return false;
                entry.nid.hBalloonIcon = entry.ownedBalloonIcon;
            }

            /* Do not discard an existing registration until all resources for
             * the replacement have been copied successfully. */
            if (it != entries_.end())
            {
                if (focusedToken_ == it->token)
                    focusedToken_ = 0;
                entries_.erase(it);
            }
            entries_.push_back(std::move(entry));
            publish_snapshot();
            return true;
        }

        case NIM_MODIFY:
            if (it == entries_.end())
                return false;
            if (!modify_entry(*it, nid)) return false;
            publish_snapshot();
            return true;

        case NIM_DELETE:
            if (it == entries_.end())
                return false;
            if (focusedToken_ == it->token)
                focusedToken_ = 0;
            entries_.erase(it);
            publish_snapshot();
            return true;

        case NIM_SETVERSION:
            if (it == entries_.end())
                return false;
            if (nid.uVersion != 0 && nid.uVersion != NOTIFYICON_VERSION &&
                nid.uVersion != NOTIFYICON_VERSION_4)
                return false;
            it->version = nid.uVersion;
            it->nid.uVersion = nid.uVersion;
            publish_snapshot();
            return true;

        case NIM_SETFOCUS:
            if (it == entries_.end())
                return false;
            focusedToken_ = it->token;
            publish_snapshot();
            return true;

        default:
            return false;
        }
    }

    static bool modify_entry(TrayEntry& entry, const NOTIFYICONDATAW& incoming)
    {
        const UINT flags = incoming.uFlags;

        /* Copy replacement handles before mutating the old entry.  The caller
         * is allowed to destroy its HICON immediately after Shell_NotifyIcon
         * returns, so retaining a foreign raw handle is not safe. */
        HICON newIcon = nullptr;
        HICON newBalloonIcon = nullptr;
        if ((flags & NIF_ICON) && incoming.hIcon)
        {
            newIcon = CopyIcon(incoming.hIcon);
            if (!newIcon)
                return false;
        }
        if ((flags & NIF_INFO) && incoming.hBalloonIcon)
        {
            newBalloonIcon = CopyIcon(incoming.hBalloonIcon);
            if (!newBalloonIcon)
            {
                if (newIcon)
                    DestroyIcon(newIcon);
                return false;
            }
        }

        if (flags & NIF_MESSAGE)
            entry.nid.uCallbackMessage = incoming.uCallbackMessage;
        if (flags & NIF_ICON)
        {
            if (entry.ownedIcon)
                DestroyIcon(entry.ownedIcon);
            entry.ownedIcon = newIcon;
            entry.nid.hIcon = newIcon;
        }
        if (flags & NIF_TIP)
        {
            std::memcpy(entry.nid.szTip, incoming.szTip, sizeof(entry.nid.szTip));
            entry.nid.szTip[array_count(entry.nid.szTip) - 1] = L'\0';
        }
        if (flags & NIF_STATE)
        {
            entry.nid.dwState = (entry.nid.dwState & ~incoming.dwStateMask) |
                                (incoming.dwState & incoming.dwStateMask);
            entry.nid.dwStateMask |= incoming.dwStateMask;
        }
        if (flags & NIF_INFO)
        {
            if (entry.ownedBalloonIcon)
                DestroyIcon(entry.ownedBalloonIcon);
            entry.ownedBalloonIcon = newBalloonIcon;
            entry.nid.hBalloonIcon = newBalloonIcon;
            std::memcpy(entry.nid.szInfo, incoming.szInfo, sizeof(entry.nid.szInfo));
            std::memcpy(entry.nid.szInfoTitle, incoming.szInfoTitle,
                        sizeof(entry.nid.szInfoTitle));
            entry.nid.dwInfoFlags = incoming.dwInfoFlags;
            entry.nid.uTimeout = incoming.uTimeout;
        }
        entry.nid.uFlags |= flags;
        return true;
    }

    bool on_copy_data(WPARAM wParam, LPARAM lParam)
    {
        const auto* copy = reinterpret_cast<const COPYDATASTRUCT*>(lParam);
        if (!copy || !copy->lpData || copy->cbData == 0 ||
            copy->cbData > kMaxCopyDataBytes)
            return false;

        /* dwData 0 is the AppBar protocol.  Returning TRUE without actually
         * processing APPBARDATA would make SHAppBarMessage report success even
         * though the work area was never reserved. */
        if (copy->dwData == kAppBarCopyData)
            return false;

        /* dwData 3 is Shell_NotifyIconGetRect.  The renderer does not yet own
         * icon rectangles, so do not fabricate a successful answer. */
        if (copy->dwData == kIconRectCopyData)
            return false;

        if (copy->dwData != kTrayCopyData)
            return false;

        const BYTE* bytes = static_cast<const BYTE*>(copy->lpData);
        DWORD command = 0;
        NOTIFYICONDATAW nid{};

        bool parsed = parse_packed_shelldata(bytes, copy->cbData, command, nid);
        if (!parsed)
            parsed = parse_native_traynotifydata(bytes, copy->cbData, command, nid);
        if (!parsed)
        {
            debug_log(L"Rejected malformed or unsupported tray WM_COPYDATA payload.");
            return false;
        }

        /* WM_COPYDATA.wParam identifies the process-side sending window; it
         * is not a reliable substitute for NOTIFYICONDATA.hWnd.  Shell32 may
         * use an internal sender window, so ownership is validated from the
         * NID itself in apply_notification(). */
        (void)wParam;

        const bool ok = apply_notification(command, nid);
        if (ok)
        {
            wchar_t line[160]{};
            std::swprintf(line, array_count(line), L"Accepted notification-area command %lu; icons=%llu",
                          static_cast<unsigned long>(command),
                          static_cast<unsigned long long>(entries_.size()));
            debug_log(line);
        }
        return ok;
    }

    void cleanup_dead_owners()
    {
        const auto oldSize = entries_.size();
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
            [](const TrayEntry& entry)
            {
                if (!entry.nid.hWnd || !IsWindow(entry.nid.hWnd))
                    return true;
                DWORD currentPid = 0;
                GetWindowThreadProcessId(entry.nid.hWnd, &currentPid);
                return currentPid == 0 || currentPid != entry.ownerPid;
            }), entries_.end());

        if (entries_.size() != oldSize)
        {
            const bool focusStillExists = std::any_of(entries_.begin(), entries_.end(),
                [this](const TrayEntry& entry) { return entry.token == focusedToken_; });
            if (!focusStillExists)
                focusedToken_ = 0;
            debug_log(L"Removed notification icons whose owner windows had exited.");
            publish_snapshot();
        }
    }

    void on_taskbar_created()
    {
        clear_entries();
        publish_snapshot();
        debug_log(L"TaskbarCreated received; cleared old registrations and awaiting client re-registration.");
    }

    void dispatch_callback(TrayEntry& entry, UINT eventMessage, POINT screenPoint)
    {
        if (!entry.nid.hWnd || !IsWindow(entry.nid.hWnd) ||
            !(entry.nid.uFlags & NIF_MESSAGE) ||
            entry.nid.uCallbackMessage < WM_USER)
            return;

        /* The documented tray callback vocabulary differs by version.
         * Legacy clients receive the icon ID in wParam and the mouse message
         * in lParam.  VERSION_4 clients receive (event << 16 | icon ID) in
         * wParam and signed screen coordinates packed into lParam. */
        if (entry.version != NOTIFYICON_VERSION_4)
        {
            if (eventMessage == NIN_SELECT || eventMessage == NIN_KEYSELECT)
                eventMessage = WM_LBUTTONUP;
            else if (eventMessage == WM_CONTEXTMENU)
                eventMessage = WM_RBUTTONUP;
        }

        if (eventMessage == WM_CONTEXTMENU || eventMessage == WM_RBUTTONUP)
        {
            /* Many tray applications show a popup menu from their callback.
             * Foreground activation is required for that menu to dismiss
             * correctly when the user clicks elsewhere. */
            SetForegroundWindow(entry.nid.hWnd);
        }

        if (entry.version == NOTIFYICON_VERSION_4)
        {
            const WPARAM packedEvent = MAKELONG(
                LOWORD(entry.nid.uID), LOWORD(eventMessage));
            const LPARAM packedPoint = MAKELONG(
                static_cast<WORD>(screenPoint.x),
                static_cast<WORD>(screenPoint.y));
            PostMessageW(entry.nid.hWnd, entry.nid.uCallbackMessage,
                         packedEvent, packedPoint);
        }
        else
        {
            PostMessageW(entry.nid.hWnd, entry.nid.uCallbackMessage,
                         static_cast<WPARAM>(entry.nid.uID),
                         static_cast<LPARAM>(eventMessage));
        }
    }

    static bool is_supported_input_event(UINT eventMessage)
    {
        switch (eventMessage)
        {
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_CONTEXTMENU:
        case NIN_SELECT:
        case NIN_KEYSELECT:
            return true;
        default:
            return false;
        }
    }

    void invoke_token(std::uint32_t token, UINT eventMessage)
    {
        /* The renderer is a separate process. Accept only the small set of
         * notification-area input events it is allowed to synthesize. */
        if (!is_supported_input_event(eventMessage))
            return;
        const auto it = std::find_if(entries_.begin(), entries_.end(),
            [token](const TrayEntry& entry) { return entry.token == token; });
        if (it == entries_.end())
            return;
        POINT point{};
        GetCursorPos(&point);
        dispatch_callback(*it, eventMessage, point);
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message,
                                        WPARAM wParam, LPARAM lParam)
    {
        TrayHost* self = reinterpret_cast<TrayHost*>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        if (message == WM_NCCREATE)
        {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<TrayHost*>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(self));
        }

        if (self)
            return self->handle_message(hwnd, message, wParam, lParam);
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    LRESULT handle_message(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_COPYDATA)
            return on_copy_data(wParam, lParam) ? TRUE : FALSE;

        if (message == trayipc::kInvokeMessage)
        {
            invoke_token(static_cast<std::uint32_t>(wParam),
                         static_cast<UINT>(lParam));
            return 0;
        }

        if (message == WM_TIMER)
        {
            if (wParam == kCleanupTimer)
                cleanup_dead_owners();
            else if (wParam == kStartupBroadcastTimer)
            {
                KillTimer(hwnd, kStartupBroadcastTimer);
                if (taskbarCreated_)
                {
                    /* This is the documented signal clients use to re-add
                     * notification icons after a shell/taskbar is created. */
                    broadcast_taskbar_created();
                    debug_log(L"Broadcast TaskbarCreated to logged-on applications.");
                }
            }
            return 0;
        }

        if (taskbarCreated_ && message == taskbarCreated_)
        {
            on_taskbar_created();
            return 0;
        }

        switch (message)
        {
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam)
            {
                clear_entries();
                publish_snapshot();
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kCleanupTimer);
            KillTimer(hwnd, kStartupBroadcastTimer);
            clear_entries();
            publish_snapshot();
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }
};

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    TrayHost host;
    return host.run();
}
