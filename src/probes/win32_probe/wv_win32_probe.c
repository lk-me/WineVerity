#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WINDOWS 64
#define MAX_CONTROLS_PER_WIN 256

typedef struct {
    HWND hwnd;
    wchar_t class_name[128];
    wchar_t text[256];
    RECT rect;
    BOOL visible;
    BOOL enabled;
    BOOL sensitive;
    BOOL destructive;
    const char *role;
} ControlItem;

typedef struct {
    HWND hwnd;
    DWORD pid;
    wchar_t class_name[128];
    wchar_t title[256];
    RECT rect;
    ControlItem controls[MAX_CONTROLS_PER_WIN];
    int control_count;
} WindowItem;

static WindowItem g_windows[MAX_WINDOWS];
static int g_window_count = 0;

static void print_json_escaped_utf8(const char *s) {
    putchar('"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p != 0; ++p) {
            unsigned char c = *p;
            if (c == '"') fputs("\\\"", stdout);
            else if (c == '\\') fputs("\\\\", stdout);
            else if (c == '\b') fputs("\\b", stdout);
            else if (c == '\f') fputs("\\f", stdout);
            else if (c == '\n') fputs("\\n", stdout);
            else if (c == '\r') fputs("\\r", stdout);
            else if (c == '\t') fputs("\\t", stdout);
            else if (c < 0x20u) printf("\\u%04x", (unsigned int)c);
            else putchar((int)c);
        }
    }
    putchar('"');
}

static void print_json_escaped_wide(const wchar_t *ws) {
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
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, buf, needed, NULL, NULL);
    if (n > 0) {
        print_json_escaped_utf8(buf);
    } else {
        fputs("\"\"", stdout);
    }
    free(buf);
}

static BOOL contains_ci(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle || needle[0] == L'\0') return FALSE;
    size_t hlen = wcslen(hay);
    size_t nlen = wcslen(needle);
    if (nlen > hlen) return FALSE;
    for (size_t i = 0; i + nlen <= hlen; ++i) {
        if (_wcsnicmp(hay + i, needle, nlen) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static const char *infer_control_role(const wchar_t *cls, LONG style) {
    if (_wcsicmp(cls, L"BUTTON") == 0) {
        LONG bt = style & BS_TYPEMASK;
        if (bt == BS_CHECKBOX || bt == BS_AUTOCHECKBOX || bt == BS_3STATE || bt == BS_AUTO3STATE) {
            return "check_box";
        }
        if (bt == BS_RADIOBUTTON || bt == BS_AUTORADIOBUTTON) {
            return "radio_button";
        }
        if (bt == BS_GROUPBOX) {
            return "group_box";
        }
        return "push_button";
    }
    if (_wcsicmp(cls, L"EDIT") == 0 || contains_ci(cls, L"RICHEDIT")) {
        return ((style & ES_PASSWORD) != 0) ? "password_edit" : "text_edit";
    }
    if (_wcsicmp(cls, L"STATIC") == 0) return "label";
    if (_wcsicmp(cls, L"COMBOBOX") == 0) return "combo_box";
    if (_wcsicmp(cls, L"LISTBOX") == 0 || contains_ci(cls, L"LISTVIEW")) return "list";
    if (contains_ci(cls, L"TABCONTROL")) return "tab_bar";
    if (contains_ci(cls, L"TOOLBAR")) return "toolbar";
    if (contains_ci(cls, L"MENU")) return "menu";
    return "control";
}

static BOOL is_sensitive_control(const wchar_t *cls, const wchar_t *text, LONG style) {
    if ((_wcsicmp(cls, L"EDIT") == 0 || contains_ci(cls, L"RICHEDIT")) && ((style & ES_PASSWORD) != 0)) {
        return TRUE;
    }
    static const wchar_t *kSensitive[] = {
        L"password", L"passwd", L"secret", L"token", L"captcha", L"otp",
        L"sign in", L"log in", L"login", L"cvv", L"credit card",
        L"\u5bc6\u7801", L"\u9a8c\u8bc1\u7801", L"\u767b\u5f55", L"\u652f\u4ed8", L"\u94f6\u884c\u5361"
    };
    for (size_t i = 0; i < sizeof(kSensitive) / sizeof(kSensitive[0]); ++i) {
        if (contains_ci(text, kSensitive[i])) return TRUE;
    }
    return FALSE;
}

static BOOL is_destructive_control(const wchar_t *text) {
    static const wchar_t *kDestructive[] = {
        L"delete", L"remove", L"format", L"erase", L"wipe", L"reset",
        L"uninstall", L"destroy", L"logout", L"sign out", L"close", L"exit",
        L"send", L"pay", L"purchase", L"transfer",
        L"\u5220\u9664", L"\u6e05\u7a7a", L"\u683c\u5f0f\u5316", L"\u5378\u8f7d",
        L"\u6ce8\u9500", L"\u5173\u95ed", L"\u9000\u51fa", L"\u53d1\u9001", L"\u4ed8\u6b3e", L"\u8d2d\u4e70"
    };
    for (size_t i = 0; i < sizeof(kDestructive) / sizeof(kDestructive[0]); ++i) {
        if (contains_ci(text, kDestructive[i])) return TRUE;
    }
    return FALSE;
}

static BOOL CALLBACK enum_child_proc(HWND child, LPARAM lparam) {
    WindowItem *win = (WindowItem *)lparam;
    if (!win || win->control_count >= MAX_CONTROLS_PER_WIN) {
        return FALSE;
    }
    ControlItem *item = &win->controls[win->control_count];
    memset(item, 0, sizeof(*item));
    item->hwnd = child;
    GetClassNameW(child, item->class_name, (int)(sizeof(item->class_name) / sizeof(item->class_name[0])));
    GetWindowRect(child, &item->rect);
    item->visible = IsWindowVisible(child);
    item->enabled = IsWindowEnabled(child);

    LONG style = GetWindowLongW(child, GWL_STYLE);
    item->role = infer_control_role(item->class_name, style);
    BOOL is_pwd_edit = (_wcsicmp(item->class_name, L"EDIT") == 0 || contains_ci(item->class_name, L"RICHEDIT"))
                       && ((style & ES_PASSWORD) != 0);
    if (is_pwd_edit) {
        /* Never read live password field contents into probe memory */
        wcsncpy(item->text, L"[REDACTED_PASSWORD]", 255);
        item->text[255] = L'\0';
    } else {
        GetWindowTextW(child, item->text, (int)(sizeof(item->text) / sizeof(item->text[0])));
    }
    item->sensitive = is_pwd_edit ? TRUE : is_sensitive_control(item->class_name, item->text, style);
    item->destructive = is_destructive_control(item->text);

    win->control_count += 1;
    return TRUE;
}

static BOOL CALLBACK enum_top_proc(HWND hwnd, LPARAM lparam) {
    (void)lparam;
    if (g_window_count >= MAX_WINDOWS) {
        return FALSE;
    }
    if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    RECT rc;
    if (!GetWindowRect(hwnd, &rc)) {
        return TRUE;
    }
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w < 32 || h < 24) {
        return TRUE;
    }

    WindowItem *win = &g_windows[g_window_count];
    memset(win, 0, sizeof(*win));
    win->hwnd = hwnd;
    win->rect = rc;
    GetWindowThreadProcessId(hwnd, &win->pid);
    GetClassNameW(hwnd, win->class_name, (int)(sizeof(win->class_name) / sizeof(win->class_name[0])));
    GetWindowTextW(hwnd, win->title, (int)(sizeof(win->title) / sizeof(win->title[0])));

    /* Skip Wine desktop/tray helper windows */
    if (_wcsicmp(win->class_name, L"Desktop") == 0 || _wcsicmp(win->class_name, L"Shell_TrayWnd") == 0) {
        return TRUE;
    }

    EnumChildWindows(hwnd, enum_child_proc, (LPARAM)win);
    g_window_count += 1;
    return TRUE;
}

int main(void) {
    EnumWindows(enum_top_proc, 0);

    fputs("{\"schema_version\":\"0.2\",\"probe\":\"win32_hwnd\",\"windows\":[", stdout);
    for (int i = 0; i < g_window_count; ++i) {
        const WindowItem *w = &g_windows[i];
        if (i > 0) putchar(',');
        printf("{\"hwnd\":\"0x%llx\",\"pid\":%lu,\"title\":",
               (unsigned long long)(uintptr_t)w->hwnd,
               (unsigned long)w->pid);
        print_json_escaped_wide(w->title);
        fputs(",\"class_name\":", stdout);
        print_json_escaped_wide(w->class_name);
        printf(",\"rect\":[%ld,%ld,%ld,%ld],\"controls\":[",
               (long)w->rect.left,
               (long)w->rect.top,
               (long)(w->rect.right - w->rect.left),
               (long)(w->rect.bottom - w->rect.top));

        for (int j = 0; j < w->control_count; ++j) {
            const ControlItem *c = &w->controls[j];
            if (j > 0) putchar(',');
            printf("{\"control_id\":\"w%d_c%d\",\"hwnd\":\"0x%llx\",\"class_name\":",
                   i, j, (unsigned long long)(uintptr_t)c->hwnd);
            print_json_escaped_wide(c->class_name);
            fputs(",\"role\":", stdout);
            print_json_escaped_utf8(c->role);
            fputs(",\"name\":", stdout);
            print_json_escaped_wide(c->text);
            printf(",\"rect\":[%ld,%ld,%ld,%ld],\"visible\":%s,\"enabled\":%s,\"sensitive\":%s,\"destructive\":%s}",
                   (long)c->rect.left,
                   (long)c->rect.top,
                   (long)(c->rect.right - c->rect.left),
                   (long)(c->rect.bottom - c->rect.top),
                   c->visible ? "true" : "false",
                   c->enabled ? "true" : "false",
                   c->sensitive ? "true" : "false",
                   c->destructive ? "true" : "false");
        }
        fputs("]}", stdout);
    }
    fputs("]}\n", stdout);
    fflush(stdout);
    return 0;
}
