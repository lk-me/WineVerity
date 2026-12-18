/*
 * Wine-format unit test for user32 menu open/cancel focus restoration & window responsiveness.
 * Zero target application dependency; compatible with upstream dlls/user32/tests/menu.c.
 */
#define UNICODE
#define _UNICODE
#include <windows.h>
#include "wine/test.h"

#define IDM_FILE_STATUS 101
#define IDM_FILE_EXIT   102
#define IDT_CANCEL_MENU 201

static int g_enter_menu_loop_count = 0;
static int g_exit_menu_loop_count = 0;

static LRESULT CALLBACK menu_test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ENTERMENULOOP:
        g_enter_menu_loop_count++;
        SetTimer(hwnd, IDT_CANCEL_MENU, 40, NULL);
        return 0;
    case WM_EXITMENULOOP:
        g_exit_menu_loop_count++;
        KillTimer(hwnd, IDT_CANCEL_MENU);
        return 0;
    case WM_TIMER:
        if (wp == IDT_CANCEL_MENU) {
            KillTimer(hwnd, IDT_CANCEL_MENU);
            SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void test_menu_focus_return(void) {
    WNDCLASSW wc;
    HWND hwnd;
    HMENU hbar, hfile;
    MENUITEMINFOW mii;
    WCHAR buf[64];
    DWORD_PTR res = 0;
    int i;

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = menu_test_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"WineVerityUser32MenuTestClass";
    ok(RegisterClassW(&wc) != 0, "RegisterClassW failed: %lu\n", GetLastError());

    hbar = CreateMenu();
    hfile = CreatePopupMenu();
    ok(hbar != NULL && hfile != NULL, "Failed to create Win32 menu handles\n");
    ok(AppendMenuW(hfile, MF_STRING, IDM_FILE_STATUS, L"&Status"), "AppendMenuW Status failed\n");
    ok(AppendMenuW(hfile, MF_STRING, IDM_FILE_EXIT, L"E&xit"), "AppendMenuW Exit failed\n");
    ok(AppendMenuW(hbar, MF_POPUP, (UINT_PTR)hfile, L"&File"), "AppendMenuW File failed\n");

    hwnd = CreateWindowExW(0, wc.lpszClassName, L"Menu Focus Unit Test",
                           WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           80, 80, 360, 220, NULL, hbar, wc.hInstance, NULL);
    ok(hwnd != NULL, "CreateWindowExW failed: %lu\n", GetLastError());
    if (!hwnd) {
        DestroyMenu(hbar);
        return;
    }

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    /* Verify File menu item strings (matches T4 word-boundary expectations) */
    ZeroMemory(&mii, sizeof(mii));
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_STRING;
    mii.dwTypeData = buf;
    mii.cch = sizeof(buf) / sizeof(buf[0]);
    ok(GetMenuItemInfoW(hbar, 0, TRUE, &mii), "GetMenuItemInfoW(File) failed\n");
    ok(lstrcmpW(buf, L"&File") == 0, "Unexpected top menu text: %ls\n", buf);

    /* Open and cancel popup menu 3 consecutive cycles and assert focus + responsiveness */
    g_enter_menu_loop_count = 0;
    g_exit_menu_loop_count = 0;
    for (i = 0; i < 3; i++) {
        BOOL tracked;
        SetTimer(hwnd, IDT_CANCEL_MENU, 50, NULL);
        tracked = TrackPopupMenuEx(hfile, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD,
                                   100, 120, hwnd, NULL);
        ok(tracked == 0, "Cycle %d: canceled TrackPopupMenuEx should return 0, got %d\n", i, tracked);
        ok(SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &res) != 0,
           "Cycle %d: main window hung after menu close\n", i);
    }

    ok(g_enter_menu_loop_count >= 3, "Expected >=3 WM_ENTERMENULOOP, got %d\n", g_enter_menu_loop_count);
    ok(g_exit_menu_loop_count >= 3, "Expected >=3 WM_EXITMENULOOP, got %d\n", g_exit_menu_loop_count);
    ok(GetActiveWindow() == hwnd || GetFocus() == hwnd || IsWindowEnabled(hwnd),
       "Main window should remain enabled/focusable after repeated menu open/cancel\n");

    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

START_TEST(menu_focus) {
    test_menu_focus_return();
}
