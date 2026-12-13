#include <windows.h>

LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

int bottomMargin = 29;
BOOL running = TRUE;

// Hash table to store processed window handles
#define MAX_WINDOWS 1024
HWND processedWindows[MAX_WINDOWS] = {0};
int processedCount = 0;

BOOL IsWindowProcessed(HWND hwnd) {
    for (int i = 0; i < processedCount; i++) {
        if (processedWindows[i] == hwnd) {
            return TRUE;
        }
    }
    return FALSE;
}

void AddProcessedWindow(HWND hwnd) {
    if (processedCount < MAX_WINDOWS && !IsWindowProcessed(hwnd)) {
        processedWindows[processedCount++] = hwnd;
    }
}

void ResizeMaximizedWindow(HWND hwnd)
{
    if (!IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsWindowProcessed(hwnd)) {
        return;
    }

    char className[256];
    GetClassName(hwnd, className, sizeof(className));
    
    if (strcmp(className, "Shell_TrayWnd") == 0) {
        return;
    }

    WINDOWPLACEMENT wp;
    wp.length = sizeof(WINDOWPLACEMENT);
    
    if (GetWindowPlacement(hwnd, &wp))
    {
        // Only process maximized windows
        if (wp.showCmd != SW_MAXIMIZE) {
            return;
        }

        HMONITOR hMonitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = { sizeof(MONITORINFO) };
        GetMonitorInfo(hMonitor, &mi);
        
        int screenWidth = mi.rcWork.right - mi.rcWork.left;
        int screenHeight = mi.rcWork.bottom - mi.rcWork.top;

        LONG style = GetWindowLong(hwnd, GWL_STYLE);
        
        if ((style & WS_CAPTION) && !(style & WS_CHILD))
        {
            // First restore the window
            ShowWindow(hwnd, SW_RESTORE);
            
            // Small delay to prevent flickering
            Sleep(50);

            // Calculate new dimensions
            int newWidth = screenWidth;
            int newHeight = screenHeight - bottomMargin;

            // Set new window position and size
            SetWindowPos(hwnd, 
                       NULL, 
                       mi.rcWork.left,
                       mi.rcWork.top,
                       newWidth,
                       newHeight,
                       SWP_NOZORDER | SWP_NOACTIVATE);

            // Mark this window as processed
            AddProcessedWindow(hwnd);
        }
    }
}

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam)
{
    if (IsWindowVisible(hwnd))
    {
        char title[256];
        GetWindowText(hwnd, title, sizeof(title));
        
        if (strlen(title) > 0) {
            ResizeMaximizedWindow(hwnd);
        }
    }
    return TRUE;
}

VOID CALLBACK TimerProc(HWND hwnd, UINT uMsg, UINT_PTR idEvent, DWORD dwTime)
{
    // Clean up invalid window handles from processed list
    for (int i = 0; i < processedCount; i++) {
        if (!IsWindow(processedWindows[i])) {
            // Remove this entry by shifting remaining entries
            for (int j = i; j < processedCount - 1; j++) {
                processedWindows[j] = processedWindows[j + 1];
            }
            processedCount--;
            i--; // Recheck this index since we shifted entries
        }
    }

    EnumWindows(EnumWindowsProc, 0);
}

int WINAPI WinMain(
    HINSTANCE hInstance,
    HINSTANCE hPrevInstance,
    LPSTR lpCmdLine,
    int nCmdShow
)
{
    const char CLASS_NAME[] = "WindowResizer";
    
    WNDCLASS wc = {0};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    
    RegisterClass(&wc);
    
    HWND hwnd = CreateWindowEx(
        0,
        CLASS_NAME,
        "Window Resizer",
        WS_OVERLAPPED,
        CW_USEDEFAULT, CW_USEDEFAULT, 1, 1,
        NULL,
        NULL,
        hInstance,
        NULL
    );
    
    if (hwnd == NULL) {
        return 0;
    }
    
    // Increased timer interval to reduce CPU usage
    SetTimer(hwnd, 1, 60, TimerProc);
    
    MSG msg = {0};
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    
    return 0;
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    switch (uMsg)
    {
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}