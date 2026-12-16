#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <shellapi.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ID_BTN_CLOSE 1001
#define ID_BTN_PING  1002
#define ID_TIMER_LEAK 2001
#define ID_TIMER_SPLASH 2002
#define ID_TIMER_GROW 2003
#define ID_MENU_FILE_STATUS 3001
#define ID_MENU_FILE_EXIT   3002
#define MAX_LEAK_CHUNKS 128

typedef enum {
    MODE_NORMAL = 0,
    MODE_BLANK_WHITE,
    MODE_LOGIN_DIALOG,
    MODE_SPLASH_EXIT
} FixtureMode;

typedef struct {
    FixtureMode mode;
    DWORD delay_ms;
    BOOL refuse_close;
    BOOL high_cpu;
    BOOL broken_menu;
    BOOL corner_indicator;
    BOOL corner_lit;
    BOOL format_menu;
    DWORD grow_after_ms;
    DWORD leak_mb_per_tick;
    wchar_t title[256];
    wchar_t receipt_path[MAX_PATH];
    wchar_t args_log_path[MAX_PATH];
    DWORD click_count;
    volatile LONG stop_cpu;
    HANDLE cpu_thread;
    void *leak_chunks[MAX_LEAK_CHUNKS];
    size_t leak_count;
} FixtureState;

static FixtureState g_state;

static BOOL parse_u32_bounded(const wchar_t *text, DWORD max_val, DWORD *out) {
    if (!out) {
        return FALSE;
    }
    *out = 0;
    if (!text || text[0] == L'\0' || text[0] == L'-') {
        return FALSE;
    }
    wchar_t *end = NULL;
    unsigned long val = wcstoul(text, &end, 10);
    if (!end || *end != L'\0' || val > (unsigned long)max_val) {
        return FALSE;
    }
    *out = (DWORD)val;
    return TRUE;
}

static BOOL write_utf8_append(const wchar_t *path, const char *data, size_t len) {
    if (!path || path[0] == L'\0' || (!data && len > 0) || len > (size_t)INT_MAX) {
        return FALSE;
    }
    HANDLE file = CreateFileW(path,
                              FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL,
                              OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL,
                              NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    DWORD written = 0;
    BOOL ok = (len == 0) ? TRUE : WriteFile(file, data, (DWORD)len, &written, NULL);
    CloseHandle(file);
    return ok && written == (DWORD)len;
}

static BOOL record_launch_and_args(int argc, wchar_t **argv) {
    static const char kReceipt[] = "started\n";
    if (!write_utf8_append(g_state.receipt_path, kReceipt, sizeof(kReceipt) - 1)) {
        return FALSE;
    }
    if (g_state.args_log_path[0] == L'\0') {
        return TRUE;
    }
    for (int i = 1; i < argc; ++i) {
        int needed = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, NULL, 0, NULL, NULL);
        if (needed <= 0) {
            continue;
        }
        char *buf = (char *)malloc((size_t)needed + 1);
        if (!buf) {
            return FALSE;
        }
        int converted = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, buf, needed, NULL, NULL);
        if (converted > 1) {
            buf[converted - 1] = '\n';
            (void)write_utf8_append(g_state.args_log_path, buf, (size_t)converted);
        }
        free(buf);
    }
    return TRUE;
}

static DWORD WINAPI cpu_burn_proc(LPVOID param) {
    (void)param;
    volatile unsigned long acc = 1;
    while (InterlockedCompareExchange(&g_state.stop_cpu, 0, 0) == 0) {
        for (unsigned int i = 0; i < 1000000u; ++i) {
            acc = acc * 1664525u + 1013904223u;
        }
    }
    return (DWORD)(acc & 0u);
}

static void release_resources(void) {
    InterlockedExchange(&g_state.stop_cpu, 1);
    if (g_state.cpu_thread) {
        WaitForSingleObject(g_state.cpu_thread, 2000);
        CloseHandle(g_state.cpu_thread);
        g_state.cpu_thread = NULL;
    }
    for (size_t i = 0; i < g_state.leak_count; ++i) {
        if (g_state.leak_chunks[i]) {
            VirtualFree(g_state.leak_chunks[i], 0, MEM_RELEASE);
            g_state.leak_chunks[i] = NULL;
        }
    }
    g_state.leak_count = 0;
}

static LRESULT CALLBACK fixture_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_CREATE:
        if (g_state.mode == MODE_NORMAL) {
            HINSTANCE inst = GetModuleHandleW(NULL);
            CreateWindowW(L"STATIC",
                          L"WineVerity P0 Windows GUI Fixture Ready",
                          WS_CHILD | WS_VISIBLE,
                          20, 20, 380, 24,
                          hwnd, NULL, inst, NULL);
            CreateWindowW(L"BUTTON",
                          L"Ping Action",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          20, 64, 120, 32,
                          hwnd, (HMENU)(INT_PTR)ID_BTN_PING, inst, NULL);
            CreateWindowW(L"BUTTON",
                          L"Close",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                          160, 64, 120, 32,
                          hwnd, (HMENU)(INT_PTR)ID_BTN_CLOSE, inst, NULL);
        } else if (g_state.mode == MODE_LOGIN_DIALOG) {
            HINSTANCE inst = GetModuleHandleW(NULL);
            CreateWindowW(L"STATIC", L"Username", WS_CHILD | WS_VISIBLE,
                          20, 16, 160, 20, hwnd, NULL, inst, NULL);
            CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                            20, 40, 260, 26, hwnd, NULL, inst, NULL);
            CreateWindowW(L"STATIC", L"Password", WS_CHILD | WS_VISIBLE,
                          20, 76, 160, 20, hwnd, NULL, inst, NULL);
            CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD,
                            20, 100, 260, 26, hwnd, NULL, inst, NULL);
            CreateWindowW(L"BUTTON", L"Sign In",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                          20, 140, 110, 30, hwnd, (HMENU)(INT_PTR)ID_BTN_PING, inst, NULL);
        } else if (g_state.mode == MODE_SPLASH_EXIT) {
            SetTimer(hwnd, ID_TIMER_SPLASH, 600, NULL);
        }
        if (g_state.leak_mb_per_tick > 0) {
            SetTimer(hwnd, ID_TIMER_LEAK, 1000, NULL);
        }
        if (g_state.grow_after_ms > 0) {
            SetTimer(hwnd, ID_TIMER_GROW, g_state.grow_after_ms, NULL);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (g_state.mode == MODE_BLANK_WHITE) {
            FillRect(hdc, &ps.rcPaint, (HBRUSH)GetStockObject(WHITE_BRUSH));
        } else {
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH bg = CreateSolidBrush(RGB(236, 242, 248));
            FillRect(hdc, &rc, bg);
            DeleteObject(bg);
            if (g_state.mode == MODE_NORMAL) {
                HBRUSH accent = CreateSolidBrush(RGB(42, 110, 187));
                RECT bar = {20, 118, 380, 146};
                FillRect(hdc, &bar, accent);
                DeleteObject(accent);
                if (g_state.corner_indicator && g_state.corner_lit) {
                    HBRUSH corner = CreateSolidBrush(RGB(0, 150, 0));
                    RECT cr = {335, 159, 400, 199};
                    FillRect(hdc, &cr, corner);
                    DeleteObject(corner);
                }
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wparam) == ID_BTN_CLOSE || LOWORD(wparam) == ID_MENU_FILE_EXIT) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        if (LOWORD(wparam) == ID_BTN_PING || LOWORD(wparam) == ID_MENU_FILE_STATUS) {
            g_state.click_count += 1;
            wchar_t status[96];
            _snwprintf(status, sizeof(status) / sizeof(status[0]),
                       L"%ls [clicks=%lu]", g_state.title, (unsigned long)g_state.click_count);
            status[(sizeof(status) / sizeof(status[0])) - 1] = L'\0';
            SetWindowTextW(hwnd, status);
            return 0;
        }
        break;

    case WM_SYSKEYDOWN:
        if (g_state.corner_indicator && (wparam == 'F' || wparam == 'f')) {
            g_state.corner_lit = TRUE;
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        break;

    case WM_SYSCHAR:
        if (g_state.corner_indicator && (wparam == 'F' || wparam == 'f')) {
            g_state.corner_lit = TRUE;
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (wparam == VK_ESCAPE && g_state.corner_indicator && g_state.corner_lit) {
            g_state.corner_lit = FALSE;
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (wparam == VK_RETURN) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;

    case WM_TIMER:
        if (wparam == ID_TIMER_SPLASH) {
            KillTimer(hwnd, ID_TIMER_SPLASH);
            DestroyWindow(hwnd);
            return 0;
        }
        if (wparam == ID_TIMER_GROW) {
            KillTimer(hwnd, ID_TIMER_GROW);
            SetWindowPos(hwnd, NULL, 60, 40, 920, 710, SWP_NOZORDER | SWP_SHOWWINDOW);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (wparam == ID_TIMER_LEAK && g_state.leak_count < MAX_LEAK_CHUNKS) {
            SIZE_T bytes = (SIZE_T)g_state.leak_mb_per_tick * 1024u * 1024u;
            void *mem = VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (mem) {
                unsigned char *p = (unsigned char *)mem;
                for (SIZE_T off = 0; off < bytes; off += 4096u) {
                    p[off] = (unsigned char)(g_state.leak_count & 0xffu);
                }
                g_state.leak_chunks[g_state.leak_count++] = mem;
            }
            return 0;
        }
        break;

    case WM_CLOSE:
        if (g_state.refuse_close) {
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER_LEAK);
        KillTimer(hwnd, ID_TIMER_SPLASH);
        KillTimer(hwnd, ID_TIMER_GROW);
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void init_defaults(void) {
    memset(&g_state, 0, sizeof(g_state));
    g_state.mode = MODE_NORMAL;
    wcsncpy(g_state.title, L"ExeHarbor P0 Windows fixture",
            (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
    wcsncpy(g_state.receipt_path, L"C:\\ExeHarbor P0 launches.txt",
            (sizeof(g_state.receipt_path) / sizeof(g_state.receipt_path[0])) - 1);
    wcsncpy(g_state.args_log_path, L"C:\\wv_fixture_args.txt",
            (sizeof(g_state.args_log_path) / sizeof(g_state.args_log_path[0])) - 1);
}

static void parse_cli(int argc, wchar_t **argv) {
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--blank-white") == 0) {
            g_state.mode = MODE_BLANK_WHITE;
            wcsncpy(g_state.title, L"WineVerity blank fixture",
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
        } else if (wcscmp(argv[i], L"--login-dialog") == 0) {
            g_state.mode = MODE_LOGIN_DIALOG;
            wcsncpy(g_state.title, L"WineVerity Sign In",
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
        } else if (wcscmp(argv[i], L"--splash-exit") == 0) {
            g_state.mode = MODE_SPLASH_EXIT;
            wcsncpy(g_state.title, L"Splash",
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
        } else if (wcscmp(argv[i], L"--refuse-close") == 0) {
            g_state.refuse_close = TRUE;
        } else if (wcscmp(argv[i], L"--high-cpu") == 0) {
            g_state.high_cpu = TRUE;
        } else if (wcscmp(argv[i], L"--broken-menu") == 0) {
            g_state.broken_menu = TRUE;
        } else if (wcscmp(argv[i], L"--corner-indicator") == 0) {
            g_state.corner_indicator = TRUE;
        } else if (wcscmp(argv[i], L"--format-menu") == 0) {
            g_state.format_menu = TRUE;
        } else if (wcscmp(argv[i], L"--grow-after-ms") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 60000u, &g_state.grow_after_ms);
        } else if (wcscmp(argv[i], L"--delay-ms") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 300000u, &g_state.delay_ms);
        } else if (wcscmp(argv[i], L"--leak-mb") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 64u, &g_state.leak_mb_per_tick);
        } else if (wcscmp(argv[i], L"--title") == 0 && i + 1 < argc) {
            wcsncpy(g_state.title, argv[++i],
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
            g_state.title[(sizeof(g_state.title) / sizeof(g_state.title[0])) - 1] = L'\0';
        } else if (wcscmp(argv[i], L"--receipt") == 0 && i + 1 < argc) {
            wcsncpy(g_state.receipt_path, argv[++i],
                    (sizeof(g_state.receipt_path) / sizeof(g_state.receipt_path[0])) - 1);
            g_state.receipt_path[(sizeof(g_state.receipt_path) / sizeof(g_state.receipt_path[0])) - 1] = L'\0';
        } else if (wcscmp(argv[i], L"--args-log") == 0 && i + 1 < argc) {
            wcsncpy(g_state.args_log_path, argv[++i],
                    (sizeof(g_state.args_log_path) / sizeof(g_state.args_log_path[0])) - 1);
            g_state.args_log_path[(sizeof(g_state.args_log_path) / sizeof(g_state.args_log_path[0])) - 1] = L'\0';
        }
    }
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    (void)prev;
    (void)cmdline;

    init_defaults();

    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        parse_cli(argc, argv);
        if (!record_launch_and_args(argc, argv)) {
            LocalFree(argv);
            return 5;
        }
        LocalFree(argv);
    }

    if (g_state.delay_ms > 0) {
        Sleep(g_state.delay_ms);
    }

    if (g_state.high_cpu) {
        g_state.cpu_thread = CreateThread(NULL, 0, cpu_burn_proc, NULL, 0, NULL);
    }

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = fixture_wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WineVerityFixtureWindow";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (g_state.mode == MODE_BLANK_WHITE)
        ? (HBRUSH)GetStockObject(WHITE_BRUSH)
        : (HBRUSH)(COLOR_WINDOW + 1);
    if (!RegisterClassW(&wc)) {
        release_resources();
        return 6;
    }

    HMENU hMenuBar = NULL;
    if (g_state.mode == MODE_NORMAL && !g_state.broken_menu && !g_state.corner_indicator) {
        hMenuBar = CreateMenu();
        HMENU hDropMenu = CreatePopupMenu();
        if (hMenuBar && hDropMenu) {
            BOOL ok = FALSE;
            if (g_state.format_menu) {
                ok = AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"&Font...")
                     && AppendMenuW(hDropMenu, MF_SEPARATOR, 0, NULL)
                     && AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"&Paragraph...")
                     && AppendMenuW(hMenuBar, MF_POPUP, (UINT_PTR)hDropMenu, L"&Format");
            } else {
                ok = AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"&Status\tCtrl+I")
                     && AppendMenuW(hDropMenu, MF_SEPARATOR, 0, NULL)
                     && AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_EXIT, L"E&xit\tAlt+F4")
                     && AppendMenuW(hMenuBar, MF_POPUP, (UINT_PTR)hDropMenu, L"&File");
            }
            if (!ok) {
                DestroyMenu(hDropMenu);
                DestroyMenu(hMenuBar);
                hMenuBar = NULL;
            }
        } else {
            if (hDropMenu) DestroyMenu(hDropMenu);
            if (hMenuBar) DestroyMenu(hMenuBar);
            hMenuBar = NULL;
        }
    }

    int width = (g_state.mode == MODE_SPLASH_EXIT) ? 260 : 440;
    int height = (g_state.mode == MODE_SPLASH_EXIT) ? 140 : 250;
    HWND hwnd = CreateWindowExW(0,
                                wc.lpszClassName,
                                g_state.title,
                                WS_OVERLAPPEDWINDOW,
                                100, 100, width, height,
                                NULL, hMenuBar, inst, NULL);
    if (!hwnd) {
        if (hMenuBar) DestroyMenu(hMenuBar);
        release_resources();
        return 7;
    }

    ShowWindow(hwnd, show ? show : SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    release_resources();
    return 0;
}
