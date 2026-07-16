// KeyMouse — keyboard-to-mouse tool for Windows
//
// CapsLock toggles "mouse mode" (Shift+CapsLock or Ctrl+CapsLock = normal caps toggle).
// In mouse mode:
//   I/J/K/L        move cursor (smooth, accelerating; diagonals by chording)
//   F or Space     left button  (hold = drag)
//   ;              right button
//   D              middle button
//   U / O          scroll down / up
//   M / .          scroll left / right
//   G              center cursor on current monitor
//   Shift          fast   |   Ctrl   slow / pixel-precise
//   Esc            exit mouse mode
//
// Build: g++ -O2 -static -mwindows keymouse.cpp -o keymouse.exe \
//            -lgdi32 -lshell32 -ladvapi32 -luser32

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shellapi.h>
#include <cmath>
#include <cwchar>

// ---------------------------------------------------------------- constants

static const wchar_t* APP_NAME    = L"KeyMouse";
static const wchar_t* MUTEX_NAME  = L"Local\\KeyMouseSingleton";
static const wchar_t* RUN_KEY     = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

enum {
    WM_TRAY        = WM_APP + 1,
    ID_MENU_TOGGLE = 100,
    ID_MENU_AUTORUN,
    ID_MENU_EXIT,
    TIMER_MOVE     = 1,
    TIMER_REHOOK   = 2,
};

// Movement tuning (pixels per 16 ms tick)
static const double SPEED_MIN   = 2.0;   // first tick — precise
static const double SPEED_MAX   = 24.0;  // full ramp
static const int    RAMP_TICKS  = 45;    // ~0.72 s to reach full speed
static const double FAST_MULT   = 2.5;   // Shift held
static const double SLOW_MULT   = 0.12;  // Ctrl held
static const int    SCROLL_EVERY = 3;    // wheel event every N ticks
static const int    SCROLL_STEP  = 120;  // one notch

// ---------------------------------------------------------------- state

static HHOOK       g_hook        = nullptr;
static HWND        g_hwnd        = nullptr;
static HWND        g_badge       = nullptr;
static NOTIFYICONDATAW g_nid     = {};
static HICON       g_iconIdle    = nullptr;
static HICON       g_iconActive  = nullptr;

static bool  g_mouseMode = false;

// held-key state, written by the hook, read by the timer
static bool  g_up = false, g_down = false, g_left = false, g_right = false;
static bool  g_scrollUp = false, g_scrollDown = false;
static bool  g_scrollLeft = false, g_scrollRight = false;
static bool  g_gsUp = false, g_gsDown = false;  // global Ctrl+Alt+Up/Down scroll
static bool  g_leftBtnHeld = false, g_rightBtnHeld = false, g_midBtnHeld = false;

static int    g_moveTicks  = 0;    // ticks any direction key has been held
static double g_fracX = 0, g_fracY = 0;  // sub-pixel accumulators
static int    g_scrollTick = 0;

// ---------------------------------------------------------------- helpers

static void SendMouseButton(DWORD flag)
{
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    SendInput(1, &in, sizeof(in));
}

static void SendMouseMove(int dx, int dy)
{
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    in.mi.dx = dx;
    in.mi.dy = dy;
    SendInput(1, &in, sizeof(in));
}

static void SendWheel(DWORD flag, int delta)
{
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    in.mi.mouseData = (DWORD)delta;
    SendInput(1, &in, sizeof(in));
}

static void ReleaseHeldButtons()
{
    if (g_leftBtnHeld)  { SendMouseButton(MOUSEEVENTF_LEFTUP);   g_leftBtnHeld  = false; }
    if (g_rightBtnHeld) { SendMouseButton(MOUSEEVENTF_RIGHTUP);  g_rightBtnHeld = false; }
    if (g_midBtnHeld)   { SendMouseButton(MOUSEEVENTF_MIDDLEUP); g_midBtnHeld   = false; }
}

static void ClearKeyState()
{
    g_up = g_down = g_left = g_right = false;
    g_scrollUp = g_scrollDown = g_scrollLeft = g_scrollRight = false;
    g_moveTicks = 0;
    g_fracX = g_fracY = 0;
}

// Wheel input lands on the window under the cursor. For the global scroll
// hotkeys we want to scroll the *focused* window (e.g. a terminal), so if the
// cursor is parked elsewhere, snap it over the foreground window first.
static void EnsureCursorOverForeground()
{
    HWND fg = GetForegroundWindow();
    if (!fg)
        return;
    RECT r;
    if (!GetWindowRect(fg, &r))
        return;
    POINT pt;
    GetCursorPos(&pt);
    if (!PtInRect(&r, pt))
        SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2);
}

static void CenterCursorOnMonitor()
{
    POINT pt;
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    SetCursorPos((mi.rcMonitor.left + mi.rcMonitor.right) / 2,
                 (mi.rcMonitor.top  + mi.rcMonitor.bottom) / 2);
}

// ---------------------------------------------------------------- tray icon

// Draw a simple 16x16 filled circle icon at runtime — no .ico resources needed.
static HICON MakeDotIcon(COLORREF color)
{
    const int S = 16;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, S, S);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);

    RECT r = { 0, 0, S, S };
    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    HBRUSH brush = CreateSolidBrush(color);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, 1, 1, S - 1, S - 1);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(brush);
    SelectObject(dc, oldBmp);

    // mask: all zeros -> opaque icon over the color bitmap
    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
    HDC mdc = CreateCompatibleDC(screen);
    HGDIOBJ oldMask = SelectObject(mdc, mask);
    RECT mr = { 0, 0, S, S };
    FillRect(mdc, &mr, (HBRUSH)GetStockObject(BLACK_BRUSH));
    SelectObject(mdc, oldMask);
    DeleteDC(mdc);

    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = bmp;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(bmp);
    DeleteObject(mask);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return icon;
}

static void UpdateTray()
{
    g_nid.hIcon = g_mouseMode ? g_iconActive : g_iconIdle;
    wcscpy(g_nid.szTip, g_mouseMode
        ? L"KeyMouse — MOUSE MODE ON (CapsLock to exit)"
        : L"KeyMouse — idle (CapsLock to activate)");
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// ---------------------------------------------------------------- autorun

static bool AutorunEnabled()
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    bool found = RegQueryValueExW(key, APP_NAME, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return found;
}

static void SetAutorun(bool enable)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    if (enable) {
        wchar_t path[MAX_PATH + 2];
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        swprintf(path, MAX_PATH + 2, L"\"%s\"", exe);
        RegSetValueExW(key, APP_NAME, 0, REG_SZ, (const BYTE*)path,
                       (DWORD)((wcslen(path) + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, APP_NAME);
    }
    RegCloseKey(key);
}

// ---------------------------------------------------------------- badge

static LRESULT CALLBACK BadgeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);

        HBRUSH bg = CreateSolidBrush(RGB(24, 26, 27));
        FillRect(dc, &r, bg);
        DeleteObject(bg);

        HBRUSH dot = CreateSolidBrush(RGB(46, 204, 113));
        HGDIOBJ oldBrush = SelectObject(dc, dot);
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, 10, r.bottom / 2 - 5, 20, r.bottom / 2 + 5);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
        DeleteObject(dot);

        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(236, 240, 241));
        HFONT font = CreateFontW(-14, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(dc, font);
        RECT tr = r;
        tr.left = 28;
        DrawTextW(dc, L"MOUSE", -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        SelectObject(dc, oldFont);
        DeleteObject(font);

        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void CreateBadge(HINSTANCE inst)
{
    WNDCLASSW wc = {};
    wc.lpfnWndProc = BadgeProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"KeyMouseBadge";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    const int W = 96, H = 32;
    int x = GetSystemMetrics(SM_CXSCREEN) - W - 16;
    g_badge = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        L"KeyMouseBadge", L"", WS_POPUP,
        x, 12, W, H, nullptr, nullptr, inst, nullptr);
    SetLayeredWindowAttributes(g_badge, 0, 225, LWA_ALPHA);
}

static void ShowBadge(bool show)
{
    ShowWindow(g_badge, show ? SW_SHOWNOACTIVATE : SW_HIDE);
}

// ---------------------------------------------------------------- mode toggle

static void SetMouseMode(bool on)
{
    if (g_mouseMode == on)
        return;
    g_mouseMode = on;
    if (!on) {
        ReleaseHeldButtons();
        ClearKeyState();
    }
    ShowBadge(on);
    UpdateTray();
}

// ---------------------------------------------------------------- keyboard hook

// Returns true if the key event was consumed.
static bool HandleKey(DWORD vk, bool down)
{
    // CapsLock: toggle mouse mode. Shift+CapsLock or Ctrl+CapsLock = real caps toggle.
    if (vk == VK_CAPITAL) {
        if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) ||
            (GetAsyncKeyState(VK_CONTROL) & 0x8000))
            return false;                       // pass through: normal CapsLock
        if (down)
            SetMouseMode(!g_mouseMode);
        return true;
    }

    // Global scroll hotkeys: Ctrl+Alt+Up / Ctrl+Alt+Down work in any mode.
    // Hold to keep scrolling; add Shift for turbo.
    if (vk == VK_UP || vk == VK_DOWN) {
        bool& held = (vk == VK_UP) ? g_gsUp : g_gsDown;
        if (down) {
            bool chord = (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                         (GetAsyncKeyState(VK_MENU)    & 0x8000);
            if (chord) {
                if (!held)
                    EnsureCursorOverForeground();
                held = true;
                return true;
            }
        } else if (held) {
            held = false;   // always stop on release, even if modifiers lifted first
            return true;
        }
    }

    if (!g_mouseMode)
        return false;

    switch (vk) {
    case VK_ESCAPE:
        if (down)
            SetMouseMode(false);
        return true;

    // movement
    case 'I': g_up    = down; if (!g_up && !g_down && !g_left && !g_right) g_moveTicks = 0; return true;
    case 'K': g_down  = down; if (!g_up && !g_down && !g_left && !g_right) g_moveTicks = 0; return true;
    case 'J': g_left  = down; if (!g_up && !g_down && !g_left && !g_right) g_moveTicks = 0; return true;
    case 'L': g_right = down; if (!g_up && !g_down && !g_left && !g_right) g_moveTicks = 0; return true;

    // buttons (hold-to-drag)
    case 'F':
    case VK_SPACE:
        if (down && !g_leftBtnHeld)  { SendMouseButton(MOUSEEVENTF_LEFTDOWN);  g_leftBtnHeld  = true;  }
        if (!down && g_leftBtnHeld)  { SendMouseButton(MOUSEEVENTF_LEFTUP);    g_leftBtnHeld  = false; }
        return true;
    case VK_OEM_1:  // ;
        if (down && !g_rightBtnHeld) { SendMouseButton(MOUSEEVENTF_RIGHTDOWN); g_rightBtnHeld = true;  }
        if (!down && g_rightBtnHeld) { SendMouseButton(MOUSEEVENTF_RIGHTUP);   g_rightBtnHeld = false; }
        return true;
    case 'D':
        if (down && !g_midBtnHeld)   { SendMouseButton(MOUSEEVENTF_MIDDLEDOWN); g_midBtnHeld  = true;  }
        if (!down && g_midBtnHeld)   { SendMouseButton(MOUSEEVENTF_MIDDLEUP);   g_midBtnHeld  = false; }
        return true;

    // scroll
    case 'U': g_scrollDown  = down; return true;
    case 'O': g_scrollUp    = down; return true;
    case 'M': g_scrollLeft  = down; return true;
    case VK_OEM_PERIOD: g_scrollRight = down; return true;

    // utility
    case 'G':
        if (down)
            CenterCursorOnMonitor();
        return true;
    }

    return false;  // everything else (incl. Shift/Ctrl modifiers) passes through
}

static LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        if (!(k->flags & LLKHF_INJECTED)) {
            bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
            if (HandleKey(k->vkCode, down))
                return 1;   // swallow
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

static void InstallHook(HINSTANCE inst)
{
    if (g_hook)
        UnhookWindowsHookEx(g_hook);
    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, inst, 0);
}

// ---------------------------------------------------------------- movement timer

static void OnMoveTick()
{
    if (!g_mouseMode) {
        // global scroll hotkeys still work outside mouse mode
        g_scrollTick++;
        if (g_scrollTick >= SCROLL_EVERY) {
            g_scrollTick = 0;
            int step = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? SCROLL_STEP * 3 : SCROLL_STEP;
            if (g_gsUp)   SendWheel(MOUSEEVENTF_WHEEL,  step);
            if (g_gsDown) SendWheel(MOUSEEVENTF_WHEEL, -step);
        }
        return;
    }

    // --- cursor movement
    int dx = (g_right ? 1 : 0) - (g_left ? 1 : 0);
    int dy = (g_down ? 1 : 0) - (g_up ? 1 : 0);

    if (dx || dy) {
        g_moveTicks++;
        double t = g_moveTicks >= RAMP_TICKS ? 1.0 : (double)g_moveTicks / RAMP_TICKS;
        t = t * t * (3 - 2 * t);  // smoothstep ease-in
        double speed = SPEED_MIN + (SPEED_MAX - SPEED_MIN) * t;

        if (GetAsyncKeyState(VK_SHIFT)   & 0x8000) speed *= FAST_MULT;
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) speed = speed * SLOW_MULT < 1.0 ? 1.0 : speed * SLOW_MULT;

        double norm = (dx && dy) ? 0.70710678 : 1.0;  // constant diagonal speed
        g_fracX += dx * speed * norm;
        g_fracY += dy * speed * norm;

        int ix = (int)g_fracX;
        int iy = (int)g_fracY;
        g_fracX -= ix;
        g_fracY -= iy;
        if (ix || iy)
            SendMouseMove(ix, iy);
    } else {
        g_moveTicks = 0;
        g_fracX = g_fracY = 0;
    }

    // --- scrolling
    g_scrollTick++;
    if (g_scrollTick >= SCROLL_EVERY) {
        g_scrollTick = 0;
        int mult = 1;
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) mult = 3;
        bool slow = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        int step = slow ? SCROLL_STEP / 4 : SCROLL_STEP * mult;

        if (g_scrollUp   || g_gsUp)   SendWheel(MOUSEEVENTF_WHEEL,   step);
        if (g_scrollDown || g_gsDown) SendWheel(MOUSEEVENTF_WHEEL,  -step);
        if (g_scrollRight) SendWheel(MOUSEEVENTF_HWHEEL,  step);
        if (g_scrollLeft)  SendWheel(MOUSEEVENTF_HWHEEL, -step);
    }
}

// ---------------------------------------------------------------- main window

static LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TIMER:
        if (wp == TIMER_MOVE)
            OnMoveTick();
        else if (wp == TIMER_REHOOK)
            InstallHook(GetModuleHandleW(nullptr));  // guard against silent hook drops
        return 0;

    case WM_TRAY:
        if (lp == WM_LBUTTONUP) {
            SetMouseMode(!g_mouseMode);
        } else if (lp == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, ID_MENU_TOGGLE,
                        g_mouseMode ? L"Deactivate mouse mode\tCapsLock"
                                    : L"Activate mouse mode\tCapsLock");
            AppendMenuW(menu, MF_STRING | (AutorunEnabled() ? MF_CHECKED : 0),
                        ID_MENU_AUTORUN, L"Start with Windows");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ID_MENU_EXIT, L"Exit");

            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);  // required so the menu closes on outside click
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(menu);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_MENU_TOGGLE:  SetMouseMode(!g_mouseMode); break;
        case ID_MENU_AUTORUN: SetAutorun(!AutorunEnabled()); break;
        case ID_MENU_EXIT:    DestroyWindow(hwnd); break;
        }
        return 0;

    case WM_DESTROY:
        SetMouseMode(false);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        if (g_hook)
            UnhookWindowsHookEx(g_hook);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- entry point

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    HANDLE mutex = CreateMutexW(nullptr, TRUE, MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"KeyMouse is already running (check the system tray).",
                    APP_NAME, MB_ICONINFORMATION);
        return 0;
    }

    WNDCLASSW wc = {};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"KeyMouseMain";
    RegisterClassW(&wc);

    g_hwnd = CreateWindowExW(0, L"KeyMouseMain", APP_NAME, 0,
                             0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);

    g_iconIdle   = MakeDotIcon(RGB(128, 128, 128));
    g_iconActive = MakeDotIcon(RGB(46, 204, 113));

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_iconIdle;
    wcscpy(g_nid.szTip, L"KeyMouse — idle (CapsLock to activate)");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    CreateBadge(inst);
    InstallHook(inst);

    SetTimer(g_hwnd, TIMER_MOVE, 16, nullptr);       // ~60 fps movement
    SetTimer(g_hwnd, TIMER_REHOOK, 60 * 1000, nullptr);  // periodic hook refresh

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return (int)msg.wParam;
}
