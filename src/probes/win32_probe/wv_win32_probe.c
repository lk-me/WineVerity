#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS

#include <windows.h>
#include <ole2.h>
#include <oleauto.h>
#include <oleacc.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WINDOWS 128
#define MAX_CONTROLS_PER_WIN 4096
#define MAX_CONTROLS_GLOBAL 8192
#define MAX_MENU_DEPTH 8
#define MAX_SEEN_MENUS 256
#define MAX_MSAA_DEPTH 10
#define MAX_MSAA_NODES_PER_WIN 2048
#define MAX_MSAA_CHILDREN_PER_NODE 256

#ifndef STATE_SYSTEM_PROTECTED
#define STATE_SYSTEM_PROTECTED 0x20000000
#endif
#ifndef STATE_SYSTEM_HASPOPUP
#define STATE_SYSTEM_HASPOPUP 0x40000000
#endif
#ifndef STATE_SYSTEM_COLLAPSED
#define STATE_SYSTEM_COLLAPSED 0x00000400
#endif
#ifndef STATE_SYSTEM_INVISIBLE
#define STATE_SYSTEM_INVISIBLE 0x00008000
#endif
#ifndef STATE_SYSTEM_UNAVAILABLE
#define STATE_SYSTEM_UNAVAILABLE 0x00000001
#endif
#ifndef ROLE_SYSTEM_SPLITBUTTON
#define ROLE_SYSTEM_SPLITBUTTON 0x3E
#endif
#ifndef BS_SPLITBUTTON
#define BS_SPLITBUTTON 0x0000000CL
#endif
#ifndef BS_DEFSPLITBUTTON
#define BS_DEFSPLITBUTTON 0x0000000DL
#endif

typedef struct {
    HWND hwnd;
    wchar_t class_name[128];
    wchar_t text[256];
    wchar_t parent_path[512];
    RECT rect;
    BOOL visible;
    BOOL enabled;
    BOOL sensitive;
    BOOL destructive;
    BOOL expandable;
    int depth;
    unsigned int menu_id;
    const char *role;
    const char *source_layer;
} ControlItem;

typedef struct {
    HWND hwnd;
    DWORD pid;
    wchar_t class_name[128];
    wchar_t title[256];
    RECT rect;
    ControlItem *controls;
    int control_count;
    int control_cap;
    int msaa_count;
} WindowItem;

static WindowItem g_windows[MAX_WINDOWS];
static int g_window_count = 0;
static int g_global_control_count = 0;

typedef HRESULT (WINAPI *PFN_AccessibleObjectFromWindow)(HWND, DWORD, REFIID, void **);
typedef HRESULT (WINAPI *PFN_AccessibleChildren)(IAccessible *, LONG, LONG, VARIANT *, LONG *);

static HMODULE g_oleacc_mod = NULL;
static PFN_AccessibleObjectFromWindow g_pfnAccFromWin = NULL;
static PFN_AccessibleChildren g_pfnAccChildren = NULL;

static void init_oleacc(void) {
    g_oleacc_mod = LoadLibraryW(L"oleacc.dll");
    if (!g_oleacc_mod) return;
    g_pfnAccFromWin = (PFN_AccessibleObjectFromWindow)(void *)GetProcAddress(
        g_oleacc_mod, "AccessibleObjectFromWindow");
    g_pfnAccChildren = (PFN_AccessibleChildren)(void *)GetProcAddress(
        g_oleacc_mod, "AccessibleChildren");
}

static void shutdown_oleacc(void) {
    if (g_oleacc_mod) {
        FreeLibrary(g_oleacc_mod);
        g_oleacc_mod = NULL;
    }
    g_pfnAccFromWin = NULL;
    g_pfnAccChildren = NULL;
}

static void free_all_windows(void) {
    for (int i = 0; i < g_window_count; ++i) {
        free(g_windows[i].controls);
        g_windows[i].controls = NULL;
        g_windows[i].control_count = 0;
        g_windows[i].control_cap = 0;
    }
    g_window_count = 0;
    g_global_control_count = 0;
}

static ControlItem *append_control_slot(WindowItem *win) {
    if (!win) return NULL;
    if (win->control_count >= MAX_CONTROLS_PER_WIN || g_global_control_count >= MAX_CONTROLS_GLOBAL) {
        return NULL;
    }
    if (win->control_count >= win->control_cap) {
        int new_cap = (win->control_cap <= 0) ? 64 : (win->control_cap * 2);
        if (new_cap > MAX_CONTROLS_PER_WIN) new_cap = MAX_CONTROLS_PER_WIN;
        if (new_cap <= win->control_cap) return NULL;
        size_t alloc_count = (size_t)new_cap;
        if (alloc_count > SIZE_MAX / sizeof(ControlItem)) return NULL;
        ControlItem *grown = (ControlItem *)realloc(win->controls, alloc_count * sizeof(ControlItem));
        if (!grown) return NULL;
        win->controls = grown;
        win->control_cap = new_cap;
    }
    ControlItem *slot = &win->controls[win->control_count];
    memset(slot, 0, sizeof(*slot));
    win->control_count += 1;
    g_global_control_count += 1;
    return slot;
}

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

static void copy_wide_trunc(wchar_t *dst, size_t dst_cap, const wchar_t *src) {
    if (!dst || dst_cap == 0) return;
    if (!src) {
        dst[0] = L'\0';
        return;
    }
    wcsncpy(dst, src, dst_cap - 1);
    dst[dst_cap - 1] = L'\0';
}

static void append_path_segment(wchar_t *out, size_t out_cap, const wchar_t *prefix, const wchar_t *seg) {
    if (!out || out_cap == 0) return;
    if (!prefix || prefix[0] == L'\0') {
        copy_wide_trunc(out, out_cap, seg ? seg : L"");
        return;
    }
    if (!seg || seg[0] == L'\0') {
        copy_wide_trunc(out, out_cap, prefix);
        return;
    }
    _snwprintf(out, out_cap - 1, L"%ls > %ls", prefix, seg);
    out[out_cap - 1] = L'\0';
}

static void clean_menu_label(wchar_t *dst, size_t dst_cap, const wchar_t *src) {
    if (!dst || dst_cap == 0) return;
    dst[0] = L'\0';
    if (!src) return;
    size_t w = 0;
    for (size_t i = 0; src[i] != L'\0' && w + 1 < dst_cap; ++i) {
        if (src[i] == L'&') {
            if (src[i + 1] == L'&') {
                dst[w++] = L'&';
                ++i;
            }
            continue;
        }
        if (src[i] == L'\t') {
            if (w + 3 < dst_cap) {
                dst[w++] = L' ';
                dst[w++] = L'(';
                for (size_t j = i + 1; src[j] != L'\0' && w + 2 < dst_cap; ++j) {
                    dst[w++] = src[j];
                }
                dst[w++] = L')';
            }
            break;
        }
        dst[w++] = src[i];
    }
    dst[w] = L'\0';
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

static const char *infer_control_role(const wchar_t *cls, LONG style, BOOL *expandable_out) {
    if (expandable_out) *expandable_out = FALSE;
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
        if (bt == BS_SPLITBUTTON || bt == BS_DEFSPLITBUTTON) {
            if (expandable_out) *expandable_out = TRUE;
            return "split_button";
        }
        return "push_button";
    }
    if (_wcsicmp(cls, L"EDIT") == 0 || contains_ci(cls, L"RICHEDIT")) {
        return ((style & ES_PASSWORD) != 0) ? "password_edit" : "text_edit";
    }
    if (_wcsicmp(cls, L"STATIC") == 0) return "label";
    if (_wcsicmp(cls, L"COMBOBOX") == 0) {
        if (expandable_out) *expandable_out = TRUE;
        return "combo_box";
    }
    if (_wcsicmp(cls, L"LISTBOX") == 0 || contains_ci(cls, L"LISTVIEW")) return "list";
    if (contains_ci(cls, L"TABCONTROL")) {
        if (expandable_out) *expandable_out = TRUE;
        return "tab_bar";
    }
    if (contains_ci(cls, L"TOOLBAR")) return "toolbar";
    if (contains_ci(cls, L"MENU")) {
        if (expandable_out) *expandable_out = TRUE;
        return "menu";
    }
    return "control";
}

static BOOL is_skip_login_phrase(const wchar_t *text) {
    if (!text || !text[0]) return FALSE;
    static const wchar_t *kSkip[] = {
        L"\u6682\u4e0d\u767b\u5f55", /* 暂不登录 */
        L"\u8df3\u8fc7\u767b\u5f55", /* 跳过登录 */
        L"\u7a0d\u540e\u767b\u5f55", /* 稍后登录 */
        L"\u4ee5\u540e\u767b\u5f55", /* 以后登录 */
        L"\u4e0d\u767b\u5f55",       /* 不登录 */
        L"\u514d\u767b\u5f55",       /* 免登录 */
        L"\u672a\u767b\u5f55",       /* 未登录 */
        L"\u4ee5\u540e\u518d\u8bf4", /* 以后再说 */
        L"not now", L"skip sign in", L"skip login",
        L"continue without signing in", L"stay signed out", L"maybe later"
    };
    for (size_t i = 0; i < sizeof(kSkip) / sizeof(kSkip[0]); ++i) {
        if (contains_ci(text, kSkip[i])) return TRUE;
    }
    return FALSE;
}

static BOOL is_sensitive_control(const wchar_t *cls, const wchar_t *text, LONG style) {
    const BOOL is_edit = cls && (_wcsicmp(cls, L"EDIT") == 0 || contains_ci(cls, L"RICHEDIT"));
    if (is_edit && ((style & ES_PASSWORD) != 0)) {
        return TRUE;
    }
    static const wchar_t *kStrictSensitive[] = {
        L"password", L"passwd", L"secret", L"token", L"captcha", L"otp",
        L"cvv", L"credit card",
        L"\u5bc6\u7801",             /* 密码 */
        L"\u9a8c\u8bc1\u7801",       /* 验证码 */
        L"\u626b\u7801\u767b\u5f55", /* 扫码登录 */
        L"\u5fae\u4fe1\u626b\u7801", /* 微信扫码 */
        L"\u652f\u4ed8",             /* 支付 */
        L"\u94f6\u884c\u5361"        /* 银行卡 */
    };
    for (size_t i = 0; i < sizeof(kStrictSensitive) / sizeof(kStrictSensitive[0]); ++i) {
        if (contains_ci(text, kStrictSensitive[i])) return TRUE;
    }
    if (is_edit) {
        static const wchar_t *kEditLogin[] = {
            L"sign in", L"log in", L"login", L"account",
            L"\u8d26\u53f7", /* 账号 */
            L"\u767b\u5f55"  /* 登录 */
        };
        for (size_t i = 0; i < sizeof(kEditLogin) / sizeof(kEditLogin[0]); ++i) {
            if (contains_ci(text, kEditLogin[i])) return TRUE;
        }
    }
    return FALSE;
}

static BOOL is_destructive_control(const wchar_t *text) {
    if (is_skip_login_phrase(text)) {
        static const wchar_t *kHardDestructive[] = {
            L"delete", L"format", L"erase", L"wipe", L"uninstall", L"destroy",
            L"pay", L"purchase", L"transfer",
            L"\u5220\u9664", L"\u6e05\u7a7a", L"\u683c\u5f0f\u5316",
            L"\u5378\u8f7d", L"\u4ed8\u6b3e", L"\u8d2d\u4e70"
        };
        for (size_t i = 0; i < sizeof(kHardDestructive) / sizeof(kHardDestructive[0]); ++i) {
            if (contains_ci(text, kHardDestructive[i])) return TRUE;
        }
        return FALSE;
    }
    static const wchar_t *kDestructive[] = {
        L"delete", L"remove", L"format", L"erase", L"wipe", L"reset",
        L"uninstall", L"destroy", L"logout", L"sign out",
        L"sign in", L"log in", L"login", L"close", L"exit",
        L"send", L"pay", L"purchase", L"transfer",
        L"\u5220\u9664", L"\u6e05\u7a7a", L"\u683c\u5f0f\u5316", L"\u5378\u8f7d",
        L"\u6ce8\u9500", L"\u7acb\u5373\u767b\u5f55", L"\u767b\u5f55",
        L"\u5173\u95ed", L"\u9000\u51fa", L"\u53d1\u9001", L"\u4ed8\u6b3e", L"\u8d2d\u4e70"
    };
    for (size_t i = 0; i < sizeof(kDestructive) / sizeof(kDestructive[0]); ++i) {
        if (contains_ci(text, kDestructive[i])) return TRUE;
    }
    return FALSE;
}

static BOOL is_duplicate_control(const WindowItem *win,
                                 const char *role,
                                 const wchar_t *text,
                                 const wchar_t *parent_path,
                                 const RECT *rc) {
    if (!win || !role || !text || !rc) return FALSE;
    for (int i = 0; i < win->control_count; ++i) {
        const ControlItem *ex = &win->controls[i];
        if (strcmp(ex->role, role) != 0) continue;
        if (_wcsicmp(ex->text, text) != 0) continue;
        if (_wcsicmp(ex->parent_path, parent_path ? parent_path : L"") != 0) continue;
        int dx = abs((int)(ex->rect.left - rc->left));
        int dy = abs((int)(ex->rect.top - rc->top));
        if (dx <= 4 && dy <= 4) return TRUE;
    }
    return FALSE;
}

static BOOL CALLBACK enum_child_proc(HWND child, LPARAM lparam) {
    WindowItem *win = (WindowItem *)lparam;
    if (!win || win->control_count >= MAX_CONTROLS_PER_WIN || g_global_control_count >= MAX_CONTROLS_GLOBAL) {
        return FALSE;
    }
    ControlItem *item = append_control_slot(win);
    if (!item) return FALSE;

    item->hwnd = child;
    item->source_layer = "hwnd";
    item->depth = 1;
    GetClassNameW(child, item->class_name, (int)(sizeof(item->class_name) / sizeof(item->class_name[0])));
    GetWindowRect(child, &item->rect);
    item->visible = IsWindowVisible(child);
    item->enabled = IsWindowEnabled(child);

    LONG style = GetWindowLongW(child, GWL_STYLE);
    item->role = infer_control_role(item->class_name, style, &item->expandable);
    BOOL is_pwd_edit = (_wcsicmp(item->class_name, L"EDIT") == 0 || contains_ci(item->class_name, L"RICHEDIT"))
                       && ((style & ES_PASSWORD) != 0);
    if (is_pwd_edit) {
        /* Never read live password field contents into probe memory */
        copy_wide_trunc(item->text, sizeof(item->text) / sizeof(item->text[0]), L"[REDACTED_PASSWORD]");
    } else {
        GetWindowTextW(child, item->text, (int)(sizeof(item->text) / sizeof(item->text[0])));
    }
    item->sensitive = is_pwd_edit ? TRUE : is_sensitive_control(item->class_name, item->text, style);
    item->destructive = is_destructive_control(item->text);
    return TRUE;
}

typedef struct {
    HMENU seen[MAX_SEEN_MENUS];
    int count;
} MenuVisitedSet;

static BOOL menu_mark_visited(MenuVisitedSet *set, HMENU hm) {
    if (!set || !hm) return FALSE;
    for (int i = 0; i < set->count; ++i) {
        if (set->seen[i] == hm) return FALSE;
    }
    if (set->count >= MAX_SEEN_MENUS) return FALSE;
    set->seen[set->count++] = hm;
    return TRUE;
}

static void enum_menu_recursive(HWND top_hwnd,
                                HMENU hmenu,
                                const wchar_t *parent_path,
                                int depth,
                                WindowItem *win,
                                MenuVisitedSet *visited,
                                BOOL is_popup_menu) {
    if (!hmenu || !win || depth > MAX_MENU_DEPTH) return;
    if (!menu_mark_visited(visited, hmenu)) return;

    int count = GetMenuItemCount(hmenu);
    if (count <= 0) return;
    if (count > 256) count = 256;

    /* Pre-scan visible popup row counts so we can compute exact fallback Y bands
     * if cross-process GetMenuItemRect returns empty under certain Wine builds. */
    int non_sep_total = 0;
    int sep_total = 0;
    if (is_popup_menu && depth == 1) {
        for (int k = 0; k < count; ++k) {
            MENUITEMINFOW smii;
            memset(&smii, 0, sizeof(smii));
            smii.cbSize = sizeof(smii);
            smii.fMask = MIIM_FTYPE;
            if (GetMenuItemInfoW(hmenu, (UINT)k, TRUE, &smii)) {
                if ((smii.fType & MFT_SEPARATOR) != 0) ++sep_total;
                else ++non_sep_total;
            }
        }
    }
    int seen_non_sep = 0;
    int seen_sep = 0;

    for (int i = 0; i < count; ++i) {
        if (win->control_count >= MAX_CONTROLS_PER_WIN || g_global_control_count >= MAX_CONTROLS_GLOBAL) {
            return;
        }
        wchar_t raw_buf[256];
        memset(raw_buf, 0, sizeof(raw_buf));
        MENUITEMINFOW mii;
        memset(&mii, 0, sizeof(mii));
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_STRING | MIIM_SUBMENU | MIIM_ID | MIIM_STATE | MIIM_FTYPE;
        mii.dwTypeData = raw_buf;
        mii.cch = (UINT)(sizeof(raw_buf) / sizeof(raw_buf[0]) - 1);
        if (!GetMenuItemInfoW(hmenu, (UINT)i, TRUE, &mii)) {
            continue;
        }
        if ((mii.fType & MFT_SEPARATOR) != 0) {
            ++seen_sep;
            continue;
        }
        int cur_non_sep_idx = seen_non_sep++;
        wchar_t clean_buf[256];
        clean_menu_label(clean_buf, sizeof(clean_buf) / sizeof(clean_buf[0]), raw_buf);
        if (clean_buf[0] == L'\0') {
            continue;
        }

        RECT rc;
        memset(&rc, 0, sizeof(rc));
        if (depth == 1) {
            if (is_popup_menu) {
                (void)GetMenuItemRect(NULL, hmenu, (UINT)i, &rc);
                if (rc.right <= rc.left || rc.bottom <= rc.top) {
                    (void)GetMenuItemRect(top_hwnd, hmenu, (UINT)i, &rc);
                }
                if ((rc.right <= rc.left || rc.bottom <= rc.top)
                    && non_sep_total > 0
                    && win->rect.right > win->rect.left + 8
                    && win->rect.bottom > win->rect.top + 8) {
                    long inner_top = win->rect.top + 3;
                    long inner_h = (win->rect.bottom - win->rect.top) - 6;
                    long sep_h = 7;
                    long avail_h = inner_h - (long)sep_total * sep_h;
                    if (avail_h < non_sep_total * 12) {
                        sep_h = 3;
                        avail_h = inner_h - (long)sep_total * sep_h;
                    }
                    if (avail_h > 0) {
                        long row_h = avail_h / non_sep_total;
                        if (row_h < 12) row_h = 12;
                        long y0 = inner_top + (long)cur_non_sep_idx * row_h + (long)seen_sep * sep_h;
                        rc.left = win->rect.left + 2;
                        rc.right = win->rect.right - 2;
                        rc.top = y0;
                        rc.bottom = (y0 + row_h <= win->rect.bottom - 2) ? (y0 + row_h) : (win->rect.bottom - 2);
                    }
                }
            } else {
                (void)GetMenuItemRect(top_hwnd, hmenu, (UINT)i, &rc);
                if (rc.right <= rc.left || rc.bottom <= rc.top) {
                    MENUBARINFO mbi;
                    memset(&mbi, 0, sizeof(mbi));
                    mbi.cbSize = sizeof(mbi);
                    if (GetMenuBarInfo(top_hwnd, OBJID_MENU, (LONG)(i + 1), &mbi)
                        && mbi.rcBar.right > mbi.rcBar.left
                        && mbi.rcBar.bottom > mbi.rcBar.top) {
                        rc = mbi.rcBar;
                    }
                }
            }
        }

        ControlItem *item = append_control_slot(win);
        if (!item) return;

        item->hwnd = top_hwnd;
        item->source_layer = "menu";
        copy_wide_trunc(item->class_name, sizeof(item->class_name) / sizeof(item->class_name[0]),
                        is_popup_menu ? L"#32768Menu" : L"Win32Menu");
        copy_wide_trunc(item->text, sizeof(item->text) / sizeof(item->text[0]), clean_buf);
        copy_wide_trunc(item->parent_path, sizeof(item->parent_path) / sizeof(item->parent_path[0]), parent_path);
        item->rect = rc;
        item->visible = (depth == 1) ? TRUE : FALSE;
        item->enabled = ((mii.fState & (MFS_DISABLED | MFS_GRAYED)) == 0);
        item->expandable = (mii.hSubMenu != NULL);
        item->depth = depth;
        item->menu_id = mii.wID;
        item->role = (mii.hSubMenu != NULL) ? "menu" : "menu_item";
        item->sensitive = is_sensitive_control(L"Win32Menu", item->text, 0);
        item->destructive = is_destructive_control(item->text);

        if (mii.hSubMenu != NULL) {
            wchar_t next_path[512];
            append_path_segment(next_path, sizeof(next_path) / sizeof(next_path[0]), parent_path, clean_buf);
            enum_menu_recursive(top_hwnd, mii.hSubMenu, next_path, depth + 1, win, visited, is_popup_menu);
        }
    }
}

static const char *msaa_role_to_str(LONG role, LONG state, BOOL *expandable_out, BOOL *is_container_out) {
    if (expandable_out) *expandable_out = FALSE;
    if (is_container_out) *is_container_out = FALSE;
    if ((state & (STATE_SYSTEM_HASPOPUP | STATE_SYSTEM_COLLAPSED)) != 0) {
        if (expandable_out) *expandable_out = TRUE;
    }
    switch (role) {
    case ROLE_SYSTEM_PUSHBUTTON:
        return "push_button";
    case ROLE_SYSTEM_BUTTONDROPDOWN:
    case ROLE_SYSTEM_BUTTONMENU:
    case ROLE_SYSTEM_BUTTONDROPDOWNGRID:
        if (expandable_out) *expandable_out = TRUE;
        return "dropdown_button";
    case ROLE_SYSTEM_SPLITBUTTON:
        if (expandable_out) *expandable_out = TRUE;
        return "split_button";
    case ROLE_SYSTEM_CHECKBUTTON:
        return "check_box";
    case ROLE_SYSTEM_RADIOBUTTON:
        return "radio_button";
    case ROLE_SYSTEM_COMBOBOX:
        if (expandable_out) *expandable_out = TRUE;
        return "combo_box";
    case ROLE_SYSTEM_PAGETAB:
        if (expandable_out) *expandable_out = TRUE;
        return "tab_item";
    case ROLE_SYSTEM_PAGETABLIST:
        if (is_container_out) *is_container_out = TRUE;
        return "tab_bar";
    case ROLE_SYSTEM_MENUITEM:
        return "menu_item";
    case ROLE_SYSTEM_MENUBAR:
    case ROLE_SYSTEM_MENUPOPUP:
        if (is_container_out) *is_container_out = TRUE;
        return "menu";
    case ROLE_SYSTEM_TOOLBAR:
    case ROLE_SYSTEM_GROUPING:
    case ROLE_SYSTEM_PROPERTYPAGE:
    case ROLE_SYSTEM_PANE:
    case ROLE_SYSTEM_CLIENT:
    case ROLE_SYSTEM_WINDOW:
    case ROLE_SYSTEM_DIALOG:
    case ROLE_SYSTEM_LIST:
    case ROLE_SYSTEM_OUTLINE:
        if (is_container_out) *is_container_out = TRUE;
        return "group_box";
    case ROLE_SYSTEM_LISTITEM:
        return "list_item";
    case ROLE_SYSTEM_OUTLINEITEM:
        return "tree_item";
    case ROLE_SYSTEM_TEXT:
        return ((state & STATE_SYSTEM_PROTECTED) != 0) ? "password_edit" : "text_edit";
    case ROLE_SYSTEM_LINK:
        return "push_button";
    case ROLE_SYSTEM_STATICTEXT:
        return "label";
    default:
        return "control";
    }
}

static BOOL is_msaa_interactive_role(const char *r) {
    if (!r) return FALSE;
    return strcmp(r, "push_button") == 0
        || strcmp(r, "dropdown_button") == 0
        || strcmp(r, "split_button") == 0
        || strcmp(r, "check_box") == 0
        || strcmp(r, "radio_button") == 0
        || strcmp(r, "combo_box") == 0
        || strcmp(r, "tab_item") == 0
        || strcmp(r, "menu_item") == 0
        || strcmp(r, "list_item") == 0
        || strcmp(r, "tree_item") == 0
        || strcmp(r, "text_edit") == 0
        || strcmp(r, "password_edit") == 0;
}

static void enum_msaa_recursive(HWND top_hwnd,
                                IAccessible *acc,
                                const wchar_t *parent_path,
                                int depth,
                                WindowItem *win) {
    if (!acc || !win || depth > MAX_MSAA_DEPTH) return;
    if (win->msaa_count >= MAX_MSAA_NODES_PER_WIN
        || win->control_count >= MAX_CONTROLS_PER_WIN
        || g_global_control_count >= MAX_CONTROLS_GLOBAL) {
        return;
    }

    VARIANT self_var;
    VariantInit(&self_var);
    self_var.vt = VT_I4;
    self_var.lVal = CHILDID_SELF;

    VARIANT role_var;
    VariantInit(&role_var);
    LONG role_id = 0;
    if (SUCCEEDED(IAccessible_get_accRole(acc, self_var, &role_var)) && role_var.vt == VT_I4) {
        role_id = role_var.lVal;
    }
    VariantClear(&role_var);

    VARIANT state_var;
    VariantInit(&state_var);
    LONG state_flags = 0;
    if (SUCCEEDED(IAccessible_get_accState(acc, self_var, &state_var)) && state_var.vt == VT_I4) {
        state_flags = state_var.lVal;
    }
    VariantClear(&state_var);

    if (depth > 0 && (state_flags & STATE_SYSTEM_INVISIBLE) != 0) {
        return;
    }

    BOOL expandable = FALSE;
    BOOL is_container = FALSE;
    const char *role_str = msaa_role_to_str(role_id, state_flags, &expandable, &is_container);

    wchar_t name_buf[256];
    name_buf[0] = L'\0';
    BOOL is_protected = ((state_flags & STATE_SYSTEM_PROTECTED) != 0);
    if (is_protected) {
        copy_wide_trunc(name_buf, sizeof(name_buf) / sizeof(name_buf[0]), L"[REDACTED_PASSWORD]");
    } else {
        BSTR bname = NULL;
        if (SUCCEEDED(IAccessible_get_accName(acc, self_var, &bname)) && bname) {
            clean_menu_label(name_buf, sizeof(name_buf) / sizeof(name_buf[0]), bname);
            SysFreeString(bname);
        }
    }

    RECT rc;
    memset(&rc, 0, sizeof(rc));
    LONG lx = 0, ly = 0, lw = 0, lh = 0;
    if (SUCCEEDED(IAccessible_accLocation(acc, &lx, &ly, &lw, &lh, self_var)) && lw > 0 && lh > 0) {
        rc.left = lx;
        rc.top = ly;
        rc.right = lx + lw;
        rc.bottom = ly + lh;
    }

    if (depth > 0 && is_msaa_interactive_role(role_str) && name_buf[0] != L'\0') {
        if (!is_duplicate_control(win, role_str, name_buf, parent_path, &rc)) {
            ControlItem *item = append_control_slot(win);
            if (item) {
                win->msaa_count += 1;
                item->hwnd = top_hwnd;
                item->source_layer = "msaa";
                copy_wide_trunc(item->class_name, sizeof(item->class_name) / sizeof(item->class_name[0]), L"MSAA");
                copy_wide_trunc(item->text, sizeof(item->text) / sizeof(item->text[0]), name_buf);
                copy_wide_trunc(item->parent_path, sizeof(item->parent_path) / sizeof(item->parent_path[0]), parent_path);
                item->rect = rc;
                item->visible = ((state_flags & STATE_SYSTEM_INVISIBLE) == 0);
                item->enabled = ((state_flags & STATE_SYSTEM_UNAVAILABLE) == 0);
                item->expandable = expandable;
                item->depth = depth;
                item->role = role_str;
                item->sensitive = is_protected ? TRUE : is_sensitive_control(L"MSAA", item->text, 0);
                item->destructive = is_destructive_control(item->text);
            }
        }
    }

    wchar_t next_path[512];
    if (depth > 0 && name_buf[0] != L'\0'
        && (is_container || strcmp(role_str, "tab_item") == 0 || strcmp(role_str, "menu_item") == 0)) {
        append_path_segment(next_path, sizeof(next_path) / sizeof(next_path[0]), parent_path, name_buf);
    } else {
        copy_wide_trunc(next_path, sizeof(next_path) / sizeof(next_path[0]), parent_path);
    }

    if (!g_pfnAccChildren) return;
    LONG child_count = 0;
    if (FAILED(IAccessible_get_accChildCount(acc, &child_count)) || child_count <= 0) {
        return;
    }
    if (child_count > MAX_MSAA_CHILDREN_PER_NODE) {
        child_count = MAX_MSAA_CHILDREN_PER_NODE;
    }

    VARIANT *children = (VARIANT *)calloc((size_t)child_count, sizeof(VARIANT));
    if (!children) return;
    for (LONG i = 0; i < child_count; ++i) {
        VariantInit(&children[i]);
    }

    LONG obtained = 0;
    if (SUCCEEDED(g_pfnAccChildren(acc, 0, child_count, children, &obtained)) && obtained > 0) {
        if (obtained > child_count) obtained = child_count;
        for (LONG i = 0; i < obtained; ++i) {
            if (win->msaa_count >= MAX_MSAA_NODES_PER_WIN
                || win->control_count >= MAX_CONTROLS_PER_WIN
                || g_global_control_count >= MAX_CONTROLS_GLOBAL) {
                break;
            }
            if (children[i].vt == VT_DISPATCH && children[i].pdispVal != NULL) {
                IAccessible *child_acc = NULL;
                if (SUCCEEDED(IDispatch_QueryInterface(children[i].pdispVal, &IID_IAccessible, (void **)&child_acc))
                    && child_acc != NULL) {
                    enum_msaa_recursive(top_hwnd, child_acc, next_path, depth + 1, win);
                    IAccessible_Release(child_acc);
                }
            } else if (children[i].vt == VT_I4 && children[i].lVal != CHILDID_SELF) {
                /* Simple child element owned by parent IAccessible */
                VARIANT c_role, c_state;
                VariantInit(&c_role);
                VariantInit(&c_state);
                LONG cr = 0, cs = 0;
                if (SUCCEEDED(IAccessible_get_accRole(acc, children[i], &c_role)) && c_role.vt == VT_I4) {
                    cr = c_role.lVal;
                }
                if (SUCCEEDED(IAccessible_get_accState(acc, children[i], &c_state)) && c_state.vt == VT_I4) {
                    cs = c_state.lVal;
                }
                VariantClear(&c_role);
                VariantClear(&c_state);
                if ((cs & STATE_SYSTEM_INVISIBLE) != 0) continue;

                BOOL c_exp = FALSE, c_cont = FALSE;
                const char *c_role_str = msaa_role_to_str(cr, cs, &c_exp, &c_cont);
                if (!is_msaa_interactive_role(c_role_str)) continue;

                wchar_t c_name[256];
                c_name[0] = L'\0';
                BOOL c_prot = ((cs & STATE_SYSTEM_PROTECTED) != 0);
                if (c_prot) {
                    copy_wide_trunc(c_name, sizeof(c_name) / sizeof(c_name[0]), L"[REDACTED_PASSWORD]");
                } else {
                    BSTR bn = NULL;
                    if (SUCCEEDED(IAccessible_get_accName(acc, children[i], &bn)) && bn) {
                        clean_menu_label(c_name, sizeof(c_name) / sizeof(c_name[0]), bn);
                        SysFreeString(bn);
                    }
                }
                if (c_name[0] == L'\0') continue;

                RECT crc;
                memset(&crc, 0, sizeof(crc));
                LONG cx = 0, cy = 0, cw = 0, ch = 0;
                if (SUCCEEDED(IAccessible_accLocation(acc, &cx, &cy, &cw, &ch, children[i])) && cw > 0 && ch > 0) {
                    crc.left = cx;
                    crc.top = cy;
                    crc.right = cx + cw;
                    crc.bottom = cy + ch;
                }
                if (!is_duplicate_control(win, c_role_str, c_name, next_path, &crc)) {
                    ControlItem *item = append_control_slot(win);
                    if (item) {
                        win->msaa_count += 1;
                        item->hwnd = top_hwnd;
                        item->source_layer = "msaa";
                        copy_wide_trunc(item->class_name, sizeof(item->class_name) / sizeof(item->class_name[0]), L"MSAA");
                        copy_wide_trunc(item->text, sizeof(item->text) / sizeof(item->text[0]), c_name);
                        copy_wide_trunc(item->parent_path, sizeof(item->parent_path) / sizeof(item->parent_path[0]), next_path);
                        item->rect = crc;
                        item->visible = ((cs & STATE_SYSTEM_INVISIBLE) == 0);
                        item->enabled = ((cs & STATE_SYSTEM_UNAVAILABLE) == 0);
                        item->expandable = c_exp;
                        item->depth = depth + 1;
                        item->role = c_role_str;
                        item->sensitive = c_prot ? TRUE : is_sensitive_control(L"MSAA", item->text, 0);
                        item->destructive = is_destructive_control(item->text);
                    }
                }
            }
        }
    }

    for (LONG i = 0; i < child_count; ++i) {
        VariantClear(&children[i]);
    }
    free(children);
}

static BOOL is_running_under_wine(void) {
    HMODULE hntdll = GetModuleHandleW(L"ntdll.dll");
    return (hntdll != NULL && GetProcAddress(hntdll, "wine_get_version") != NULL) ? TRUE : FALSE;
}

static void probe_msaa_window(HWND hwnd, WindowItem *win) {
    if (!g_pfnAccFromWin || !win) return;
    IAccessible *root = NULL;
    if (SUCCEEDED(g_pfnAccFromWin(hwnd, OBJID_CLIENT, &IID_IAccessible, (void **)&root)) && root != NULL) {
        enum_msaa_recursive(hwnd, root, L"", 0, win);
        IAccessible_Release(root);
    }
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

    /* Layer 1: Classic Win32 child controls (HWND) */
    EnumChildWindows(hwnd, enum_child_proc, (LPARAM)win);

    /* Layer 2: Win32 HMENU recursive menu bar & submenus, plus active #32768 popup menus via MN_GETHMENU! */
    HMENU hmenu = GetMenu(hwnd);
    BOOL is_popup_menu = FALSE;
    if (hmenu == NULL && _wcsicmp(win->class_name, L"#32768") == 0) {
        DWORD_PTR hm_res = 0;
        if (SendMessageTimeoutW(hwnd, 0x01E1 /* MN_GETHMENU */, 0, 0,
                                SMTO_ABORTIFHUNG | SMTO_BLOCK, 250, &hm_res) != 0
            && hm_res != 0) {
            hmenu = (HMENU)(uintptr_t)hm_res;
            is_popup_menu = TRUE;
        }
    }
    if (hmenu != NULL) {
        MenuVisitedSet visited;
        memset(&visited, 0, sizeof(visited));
        enum_menu_recursive(hwnd, hmenu, L"", 1, win, &visited, is_popup_menu);
    }

    /* Layer 3: MSAA (oleacc.dll) recursive tree with strict 2000ms budget & hang guard.
     * NOTE: Under Wine, cross-process AccessibleObjectFromWindow (WM_GETOBJECT) into apps hosting
     * RichEdit20 / Office NetUIHWND triggers Wine's unimplemented oleacc.dll!CreateStdAccessibleProxyW
     * stub and crashes the target application process (e.g. Excel 2024 on Wine 11.16 WOW64).
     * Keep Layer 1 (HWND) + Layer 2 (HMENU) active on Wine and rely on crash-free OCR/KeyTips/SoM
     * for owner-drawn Ribbons; only run cross-process MSAA on native Windows! */
    if (!is_running_under_wine()) {
        DWORD start_tick = GetTickCount();
        DWORD_PTR ping_res = 0;
        if (SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &ping_res) != 0) {
            probe_msaa_window(hwnd, win);
        }
        int initial_children = win->control_count;
        int probed_children = 0;
        for (int ci = 0; ci < initial_children && probed_children < 6; ++ci) {
            if ((GetTickCount() - start_tick) > 2000u) break;
            const ControlItem *ch = &win->controls[ci];
            if (!ch->hwnd || ch->hwnd == hwnd || !ch->visible) continue;
            if (!ch->source_layer || strcmp(ch->source_layer, "hwnd") != 0) continue;
            int cw = ch->rect.right - ch->rect.left;
            int chh = ch->rect.bottom - ch->rect.top;
            if (cw < 40 || chh < 16) continue;
            if (contains_ci(ch->class_name, L"NetUI")
                || contains_ci(ch->class_name, L"MsoCommandBar")
                || contains_ci(ch->class_name, L"NUIPane")
                || contains_ci(ch->text, L"Ribbon")) {
                if (SendMessageTimeoutW(ch->hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 150, &ping_res) != 0) {
                    probe_msaa_window(ch->hwnd, win);
                    probed_children += 1;
                }
            }
        }
    }

    g_window_count += 1;
    return TRUE;
}

int main(void) {
    HRESULT hr_com = CoInitialize(NULL);
    init_oleacc();

    EnumWindows(enum_top_proc, 0);

    fputs("{\"schema_version\":\"0.2\",\"probe\":\"win32_hwnd_menu_msaa\",\"windows\":[", stdout);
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
            printf("{\"control_id\":\"w%d_c%d\",\"hwnd\":\"0x%llx\",\"source_layer\":",
                   i, j, (unsigned long long)(uintptr_t)c->hwnd);
            print_json_escaped_utf8(c->source_layer ? c->source_layer : "hwnd");
            fputs(",\"class_name\":", stdout);
            print_json_escaped_wide(c->class_name);
            fputs(",\"role\":", stdout);
            print_json_escaped_utf8(c->role ? c->role : "control");
            fputs(",\"name\":", stdout);
            print_json_escaped_wide(c->text);
            fputs(",\"parent_path\":", stdout);
            print_json_escaped_wide(c->parent_path);
            printf(",\"depth\":%d,\"menu_id\":%u,\"expandable\":%s,\"rect\":[%ld,%ld,%ld,%ld],\"visible\":%s,\"enabled\":%s,\"sensitive\":%s,\"destructive\":%s}",
                   c->depth,
                   c->menu_id,
                   c->expandable ? "true" : "false",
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

    free_all_windows();
    shutdown_oleacc();
    if (SUCCEEDED(hr_com)) {
        CoUninitialize();
    }
    return 0;
}
