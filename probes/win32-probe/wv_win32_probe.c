#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WV_PROBE_VERSION "0.2.0"
#define MAX_TOP_WINDOWS 256
#define MAX_CONTROLS_PER_WINDOW 512
#define TEXT_QUERY_TIMEOUT_MS 200
#define MAX_TEXT_CHARS 256

#if defined(_WIN64) || defined(__x86_64__)
#define WV_PROBE_ARCH "amd64"
#else
#define WV_PROBE_ARCH "i386"
#endif

static BOOL parse_u32_bounded(const wchar_t *text, DWORD max_val, DWORD *out) {
    if (!out) {
        return FALSE;
    }
    *out = 0;
    if (!text || text[0] == L'\0' || text[0] == L'-') {
        return FALSE;
    }
    errno = 0;
    wchar_t *end = NULL;
    unsigned long val = wcstoul(text, &end, 10);
    if (errno == ERANGE || !end || *end != L'\0' || val > (unsigned long)max_val) {
        return FALSE;
    }
    *out = (DWORD)val;
    return TRUE;
}

static BOOL parse_hwnd_hex(const wchar_t *text, HWND *out) {
    if (!out) {
        return FALSE;
    }
    *out = NULL;
    if (!text || text[0] == L'\0' || text[0] == L'-') {
        return FALSE;
    }
    errno = 0;
    wchar_t *end = NULL;
    unsigned long long val = _wcstoui64(text, &end, 0);
    if (errno == ERANGE || !end || *end != L'\0' || val == 0) {
        return FALSE;
    }
    if (sizeof(uintptr_t) == 4 && val > (unsigned long long)UINT32_MAX) {
        return FALSE;
    }
    *out = (HWND)(uintptr_t)val;
    return TRUE;
}

static void print_json_escaped_utf8(const char *s) {
    putchar('"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
            unsigned char c = *p;
            switch (c) {
            case '"':  fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\b': fputs("\\b", stdout);  break;
            case '\f': fputs("\\f", stdout);  break;
            case '\n': fputs("\\n", stdout);  break;
            case '\r': fputs("\\r", stdout);  break;
            case '\t': fputs("\\t", stdout);  break;
            default:
                if (c < 0x20u) {
                    printf("\\u%04x", (unsigned int)c);
                } else {
                    putchar((int)c);
                }
                break;
            }
        }
    }
    putchar('"');
}

static void print_json_escaped_wstr(const wchar_t *ws) {
    if (!ws || ws[0] == L'\0') {
        fputs("\"\"", stdout);
        return;
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
    if (needed <= 0 || needed > 65536) {
        fputs("\"\"", stdout);
        return;
    }
    char *buf = (char *)malloc((size_t)needed);
    if (!buf) {
        fputs("\"\"", stdout);
        return;
    }
    int written = WideCharToMultiByte(CP_UTF8, 0, ws, -1, buf, needed, NULL, NULL);
    if (written <= 0) {
        free(buf);
        fputs("\"\"", stdout);
        return;
    }
    buf[needed - 1] = '\0';
    print_json_escaped_utf8(buf);
    free(buf);
}

static void query_window_text_safe(HWND hwnd, BOOL sensitive, wchar_t *out, size_t out_chars) {
    if (!out || out_chars == 0) {
        return;
    }
    out[0] = L'\0';
    if (!hwnd || sensitive) {
        return;
    }
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(hwnd,
                            WM_GETTEXT,
                            (WPARAM)out_chars,
                            (LPARAM)out,
                            SMTO_ABORTIFHUNG | SMTO_BLOCK,
                            TEXT_QUERY_TIMEOUT_MS,
                            &res) != 0) {
        out[out_chars - 1] = L'\0';
    } else {
        out[0] = L'\0';
    }
}

static const char *classify_control_role(const wchar_t *cls, LONG_PTR style, BOOL *is_sensitive) {
    if (is_sensitive) {
        *is_sensitive = FALSE;
    }
    if (!cls) {
        return "unknown";
    }
    if (_wcsicmp(cls, L"Button") == 0) {
        LONG_PTR btype = style & BS_TYPEMASK;
        if (btype == BS_CHECKBOX || btype == BS_AUTOCHECKBOX || btype == BS_3STATE || btype == BS_AUTO3STATE) {
            return "checkbox";
        }
        if (btype == BS_RADIOBUTTON || btype == BS_AUTORADIOBUTTON) {
            return "radio";
        }
        if (btype == BS_GROUPBOX) {
            return "groupbox";
        }
        return "button";
    }
    if (_wcsicmp(cls, L"Edit") == 0 || wcsstr(cls, L"RichEdit") != NULL) {
        if ((style & ES_PASSWORD) != 0) {
            if (is_sensitive) {
                *is_sensitive = TRUE;
            }
            return "password_edit";
        }
        return "edit";
    }
    if (_wcsicmp(cls, L"ComboBox") == 0) {
        return "combobox";
    }
    if (_wcsicmp(cls, L"Static") == 0) {
        return "static";
    }
    if (_wcsicmp(cls, L"ListBox") == 0 || _wcsicmp(cls, L"SysListView32") == 0) {
        return "list";
    }
    if (_wcsicmp(cls, L"SysTabControl32") == 0) {
        return "tab";
    }
    if (_wcsicmp(cls, L"ToolbarWindow32") == 0) {
        return "toolbar";
    }
    return "unknown";
}

typedef struct {
    DWORD filter_pid;
    BOOL include_hidden;
    size_t top_count;
} TopEnumCtx;

typedef struct {
    size_t child_count;
} ChildEnumCtx;

static void print_rect_json(const RECT *rc) {
    long w = (rc->right > rc->left) ? (rc->right - rc->left) : 0;
    long h = (rc->bottom > rc->top) ? (rc->bottom - rc->top) : 0;
    printf("{\"x\":%ld,\"y\":%ld,\"w\":%ld,\"h\":%ld}", rc->left, rc->top, w, h);
}

static BOOL CALLBACK enum_child_proc(HWND hwnd, LPARAM lparam) {
    ChildEnumCtx *ctx = (ChildEnumCtx *)lparam;
    if (!ctx || ctx->child_count >= MAX_CONTROLS_PER_WINDOW) {
        return FALSE;
    }

    wchar_t cls[128];
    cls[0] = L'\0';
    GetClassNameW(hwnd, cls, (int)(sizeof(cls) / sizeof(cls[0])));
    cls[(sizeof(cls) / sizeof(cls[0])) - 1] = L'\0';

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    BOOL sensitive = FALSE;
    const char *role = classify_control_role(cls, style, &sensitive);

    wchar_t text[MAX_TEXT_CHARS];
    query_window_text_safe(hwnd, sensitive, text, sizeof(text) / sizeof(text[0]));

    RECT rc;
    memset(&rc, 0, sizeof(rc));
    GetWindowRect(hwnd, &rc);

    if (ctx->child_count > 0) {
        putchar(',');
    }
    printf("{\"hwnd\":\"0x%llx\",\"ctrl_id\":%d,\"role\":\"%s\",\"sensitive\":%s,\"visible\":%s,\"enabled\":%s,\"rect\":",
           (unsigned long long)(uintptr_t)hwnd,
           GetDlgCtrlID(hwnd),
           role,
           sensitive ? "true" : "false",
           IsWindowVisible(hwnd) ? "true" : "false",
           IsWindowEnabled(hwnd) ? "true" : "false");
    print_rect_json(&rc);
    fputs(",\"class\":", stdout);
    print_json_escaped_wstr(cls);
    fputs(",\"text\":", stdout);
    print_json_escaped_wstr(text);
    putchar('}');

    ctx->child_count += 1;
    return TRUE;
}

static BOOL CALLBACK enum_top_proc(HWND hwnd, LPARAM lparam) {
    TopEnumCtx *ctx = (TopEnumCtx *)lparam;
    if (!ctx || ctx->top_count >= MAX_TOP_WINDOWS) {
        return FALSE;
    }

    BOOL visible = IsWindowVisible(hwnd);
    if (!ctx->include_hidden && !visible) {
        return TRUE;
    }

    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (ctx->filter_pid != 0 && pid != ctx->filter_pid) {
        return TRUE;
    }

    wchar_t cls[128];
    cls[0] = L'\0';
    GetClassNameW(hwnd, cls, (int)(sizeof(cls) / sizeof(cls[0])));
    cls[(sizeof(cls) / sizeof(cls[0])) - 1] = L'\0';

    wchar_t title[MAX_TEXT_CHARS];
    query_window_text_safe(hwnd, FALSE, title, sizeof(title) / sizeof(title[0]));

    RECT rc;
    RECT client_rc;
    memset(&rc, 0, sizeof(rc));
    memset(&client_rc, 0, sizeof(client_rc));
    GetWindowRect(hwnd, &rc);
    GetClientRect(hwnd, &client_rc);

    if (ctx->top_count > 0) {
        putchar(',');
    }
    printf("{\"hwnd\":\"0x%llx\",\"pid\":%lu,\"tid\":%lu,\"visible\":%s,\"enabled\":%s,\"iconic\":%s,\"rect\":",
           (unsigned long long)(uintptr_t)hwnd,
           (unsigned long)pid,
           (unsigned long)tid,
           visible ? "true" : "false",
           IsWindowEnabled(hwnd) ? "true" : "false",
           IsIconic(hwnd) ? "true" : "false");
    print_rect_json(&rc);
    fputs(",\"client_rect\":", stdout);
    print_rect_json(&client_rc);
    fputs(",\"class\":", stdout);
    print_json_escaped_wstr(cls);
    fputs(",\"title\":", stdout);
    print_json_escaped_wstr(title);
    fputs(",\"controls\":[", stdout);

    ChildEnumCtx cctx;
    cctx.child_count = 0;
    EnumChildWindows(hwnd, enum_child_proc, (LPARAM)&cctx);

    fputs("]}", stdout);
    ctx->top_count += 1;
    return TRUE;
}

static int cmd_self_test(void) {
    printf("{\"ok\":true,\"probe\":\"wv-win32-probe\",\"version\":\"%s\",\"arch\":\"%s\","
           "\"pid\":%lu,\"screen_w\":%d,\"screen_h\":%d,"
           "\"capabilities\":[\"win32_windows\",\"win32_controls\",\"win32_ping\",\"win32_close\",\"win32_processes\"]}\n",
           WV_PROBE_VERSION,
           WV_PROBE_ARCH,
           (unsigned long)GetCurrentProcessId(),
           GetSystemMetrics(SM_CXSCREEN),
           GetSystemMetrics(SM_CYSCREEN));
    return 0;
}

static int cmd_list_processes(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        printf("{\"ok\":false,\"error\":\"CreateToolhelp32Snapshot failed\",\"win32_err\":%lu}\n",
               (unsigned long)GetLastError());
        return 2;
    }

    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);

    fputs("{\"ok\":true,\"processes\":[", stdout);
    size_t count = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (count > 0) {
                putchar(',');
            }
            printf("{\"pid\":%lu,\"ppid\":%lu,\"threads\":%lu,\"exe\":",
                   (unsigned long)pe.th32ProcessID,
                   (unsigned long)pe.th32ParentProcessID,
                   (unsigned long)pe.cntThreads);
            print_json_escaped_wstr(pe.szExeFile);
            putchar('}');
            count += 1;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    fputs("]}\n", stdout);
    return 0;
}

static int cmd_list_windows(DWORD filter_pid, BOOL include_hidden) {
    TopEnumCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.filter_pid = filter_pid;
    ctx.include_hidden = include_hidden;

    fputs("{\"ok\":true,\"windows\":[", stdout);
    EnumWindows(enum_top_proc, (LPARAM)&ctx);
    printf("],\"count\":%u}\n", (unsigned int)ctx.top_count);
    return 0;
}

static int cmd_ping_window(HWND hwnd, DWORD timeout_ms) {
    if (!IsWindow(hwnd)) {
        printf("{\"ok\":false,\"hwnd\":\"0x%llx\",\"error\":\"invalid_window\"}\n",
               (unsigned long long)(uintptr_t)hwnd);
        return 3;
    }
    ULONGLONG t0 = GetTickCount64();
    DWORD_PTR res = 0;
    LRESULT ok = SendMessageTimeoutW(hwnd, WM_NULL, 0, 0,
                                     SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                     timeout_ms, &res);
    ULONGLONG elapsed = GetTickCount64() - t0;
    printf("{\"ok\":true,\"hwnd\":\"0x%llx\",\"responsive\":%s,\"elapsed_ms\":%llu,\"win32_err\":%lu}\n",
           (unsigned long long)(uintptr_t)hwnd,
           ok != 0 ? "true" : "false",
           (unsigned long long)elapsed,
           ok != 0 ? 0UL : (unsigned long)GetLastError());
    return ok != 0 ? 0 : 4;
}

static int cmd_close_window(HWND hwnd) {
    if (!IsWindow(hwnd)) {
        printf("{\"ok\":false,\"hwnd\":\"0x%llx\",\"error\":\"invalid_window\"}\n",
               (unsigned long long)(uintptr_t)hwnd);
        return 3;
    }
    BOOL posted = PostMessageW(hwnd, WM_CLOSE, 0, 0);
    printf("{\"ok\":%s,\"hwnd\":\"0x%llx\",\"posted\":%s,\"win32_err\":%lu}\n",
           posted ? "true" : "false",
           (unsigned long long)(uintptr_t)hwnd,
           posted ? "true" : "false",
           posted ? 0UL : (unsigned long)GetLastError());
    return posted ? 0 : 5;
}

int main(void) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) {
        if (argv) {
            LocalFree(argv);
        }
        fputs("{\"ok\":false,\"error\":\"usage: wv-win32-probe --self-test | --list-processes | --list-windows [--pid N] [--all] | --ping-window <hex_hwnd> [--timeout-ms N] | --close-window <hex_hwnd>\"}\n", stdout);
        return 1;
    }

    int rc = 1;
    if (wcscmp(argv[1], L"--self-test") == 0) {
        rc = cmd_self_test();
    } else if (wcscmp(argv[1], L"--list-processes") == 0) {
        rc = cmd_list_processes();
    } else if (wcscmp(argv[1], L"--list-windows") == 0) {
        DWORD filter_pid = 0;
        BOOL include_hidden = FALSE;
        BOOL args_ok = TRUE;
        for (int i = 2; i < argc; ++i) {
            if (wcscmp(argv[i], L"--all") == 0) {
                include_hidden = TRUE;
            } else if (wcscmp(argv[i], L"--pid") == 0) {
                if (i + 1 >= argc || !parse_u32_bounded(argv[++i], UINT32_MAX, &filter_pid)) {
                    args_ok = FALSE;
                    break;
                }
            } else {
                args_ok = FALSE;
                break;
            }
        }
        if (!args_ok) {
            fputs("{\"ok\":false,\"error\":\"invalid arguments for --list-windows\"}\n", stdout);
            rc = 1;
        } else {
            rc = cmd_list_windows(filter_pid, include_hidden);
        }
    } else if (wcscmp(argv[1], L"--ping-window") == 0) {
        HWND hwnd = NULL;
        DWORD timeout_ms = 5000;
        if (argc < 3 || !parse_hwnd_hex(argv[2], &hwnd)) {
            fputs("{\"ok\":false,\"error\":\"invalid hwnd for --ping-window\"}\n", stdout);
            rc = 1;
        } else {
            BOOL args_ok = TRUE;
            for (int i = 3; i < argc; ++i) {
                if (wcscmp(argv[i], L"--timeout-ms") == 0) {
                    if (i + 1 >= argc || !parse_u32_bounded(argv[++i], 60000u, &timeout_ms)) {
                        args_ok = FALSE;
                        break;
                    }
                } else {
                    args_ok = FALSE;
                    break;
                }
            }
            if (!args_ok) {
                fputs("{\"ok\":false,\"error\":\"invalid timeout for --ping-window\"}\n", stdout);
                rc = 1;
            } else {
                rc = cmd_ping_window(hwnd, timeout_ms);
            }
        }
    } else if (wcscmp(argv[1], L"--close-window") == 0) {
        HWND hwnd = NULL;
        if (argc != 3 || !parse_hwnd_hex(argv[2], &hwnd)) {
            fputs("{\"ok\":false,\"error\":\"invalid hwnd for --close-window\"}\n", stdout);
            rc = 1;
        } else {
            rc = cmd_close_window(hwnd);
        }
    } else {
        fputs("{\"ok\":false,\"error\":\"unknown command\"}\n", stdout);
        rc = 1;
    }

    LocalFree(argv);
    return rc;
}
