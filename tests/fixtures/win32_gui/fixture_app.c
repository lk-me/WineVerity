#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ID_BTN_CLOSE  1001
#define ID_BTN_PING   1002
#define ID_EDIT_DOC   1003
#define ID_EDIT_URL   1004
#define ID_BTN_SECOND 1005
#define ID_TIMER_LEAK 2001
#define ID_TIMER_SPLASH 2002
#define ID_TIMER_GROW 2003
#define ID_TIMER_SPLASH_TRANSITION 2004
#define ID_MENU_FILE_STATUS 3001
#define ID_MENU_FILE_EXIT   3002
#define MAX_LEAK_CHUNKS 128

typedef enum {
    MODE_NORMAL = 0,
    MODE_BLANK_WHITE,
    MODE_LOGIN_DIALOG,
    MODE_SPLASH_EXIT,
    MODE_OFFICE_EDITOR,
    MODE_BROWSER_MOCK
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
    BOOL profile_menu;
    BOOL no_close;
    BOOL no_reopen;
    BOOL wrong_reopen;
    BOOL drop_first_copy;
    BOOL dropped_first_copy;
    BOOL noop_ping;
    BOOL shift_buttons;
    BOOL corrupt_save;
    BOOL corrupt_pdf;
    BOOL service_listen;
    BOOL hang_triggered;
    BOOL self_close_hotkey;
    BOOL no_new_doc;
    DWORD splash_ms;
    DWORD crash_after_clicks;
    DWORD hang_after_clicks;
    DWORD hang_after_hotkeys;
    DWORD grow_after_ms;
    DWORD leak_mb_per_tick;
    wchar_t title[256];
    wchar_t splash_title[128];
    wchar_t receipt_path[MAX_PATH];
    wchar_t args_log_path[MAX_PATH];
    wchar_t last_http_body[512];
    DWORD click_count;
    DWORD second_click_count;
    DWORD tab_count;
    DWORD hotkey_count;
    HWND hwnd_edit;
    HWND hwnd_url;
    SOCKET listen_sock;
    BOOL wsa_started;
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

static BOOL write_all_file(const wchar_t *path, const unsigned char *data, size_t len) {
    if (!path || path[0] == L'\0' || (!data && len > 0) || len > (size_t)INT_MAX) {
        return FALSE;
    }
    HANDLE file = CreateFileW(path,
                              GENERIC_WRITE,
                              FILE_SHARE_READ,
                              NULL,
                              CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL,
                              NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    size_t total = 0;
    while (total < len) {
        DWORD chunk = (DWORD)((len - total > 65536u) ? 65536u : (len - total));
        DWORD written = 0;
        if (!WriteFile(file, data + total, chunk, &written, NULL) || written == 0) {
            CloseHandle(file);
            return FALSE;
        }
        total += (size_t)written;
    }
    CloseHandle(file);
    return TRUE;
}

static BOOL build_task_win_path(const wchar_t *env_name, const wchar_t *fallback_dir,
                                const wchar_t *leaf, wchar_t *out, size_t out_cap) {
    if (!out || out_cap == 0 || !leaf || leaf[0] == L'\0') {
        return FALSE;
    }
    out[0] = L'\0';
    wchar_t posix_dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(env_name, posix_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        if (!fallback_dir) return FALSE;
        wcsncpy(posix_dir, fallback_dir, MAX_PATH - 1);
        posix_dir[MAX_PATH - 1] = L'\0';
    }
    wchar_t win_dir[MAX_PATH];
    size_t pos = 0;
    if (posix_dir[0] == L'/') {
        if (pos + 2 >= MAX_PATH) return FALSE;
        win_dir[pos++] = L'Z';
        win_dir[pos++] = L':';
    }
    for (size_t i = 0; posix_dir[i] != L'\0' && pos + 1 < MAX_PATH; ++i) {
        win_dir[pos++] = (posix_dir[i] == L'/') ? L'\\' : posix_dir[i];
    }
    win_dir[pos] = L'\0';
    if (pos > 0 && win_dir[pos - 1] == L'\\') {
        win_dir[--pos] = L'\0';
    }
    int r = _snwprintf(out, out_cap, L"%ls\\%ls", win_dir, leaf);
    out[out_cap - 1] = L'\0';
    return r > 0 && (size_t)r < out_cap;
}

static uint32_t crc32_ieee(const unsigned char *buf, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)buf[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}

static void put_le16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
}

static void put_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

/* Writes a minimal, valid STORED ZIP (.docx) containing word/document.xml */
static BOOL write_minimal_docx(const wchar_t *path, const char *utf8_text) {
    static const char kEntryName[] = "word/document.xml";
    static const char kXmlPre[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:body><w:p><w:r><w:t>";
    static const char kXmlPost[] = "</w:t></w:r></w:p></w:body></w:document>";

    if (!utf8_text) utf8_text = "";
    size_t text_len = strlen(utf8_text);
    if (text_len > 262144u) text_len = 262144u;

    /* Escape &, <, > safely */
    size_t max_esc = text_len * 5u + 1u;
    char *esc = (char *)malloc(max_esc);
    if (!esc) return FALSE;
    size_t esc_len = 0;
    for (size_t i = 0; i < text_len; ++i) {
        char c = utf8_text[i];
        if (c == '&') { memcpy(esc + esc_len, "&amp;", 5); esc_len += 5; }
        else if (c == '<') { memcpy(esc + esc_len, "&lt;", 4); esc_len += 4; }
        else if (c == '>') { memcpy(esc + esc_len, "&gt;", 4); esc_len += 4; }
        else { esc[esc_len++] = c; }
    }
    esc[esc_len] = '\0';

    size_t pre_len = sizeof(kXmlPre) - 1u;
    size_t post_len = sizeof(kXmlPost) - 1u;
    size_t xml_len = pre_len + esc_len + post_len;
    size_t name_len = sizeof(kEntryName) - 1u;

    unsigned char *xml = (unsigned char *)malloc(xml_len);
    if (!xml) { free(esc); return FALSE; }
    memcpy(xml, kXmlPre, pre_len);
    memcpy(xml + pre_len, esc, esc_len);
    memcpy(xml + pre_len + esc_len, kXmlPost, post_len);
    free(esc);

    uint32_t crc = crc32_ieee(xml, xml_len);
    size_t local_hdr_len = 30u + name_len;
    size_t cd_hdr_len = 46u + name_len;
    size_t eocd_len = 22u;
    size_t total_len = local_hdr_len + xml_len + cd_hdr_len + eocd_len;

    unsigned char *zip = (unsigned char *)calloc(1u, total_len);
    if (!zip) { free(xml); return FALSE; }

    size_t off = 0;
    /* Local File Header */
    put_le32(zip + off + 0, 0x04034b50u);
    put_le16(zip + off + 4, 20u);
    put_le16(zip + off + 8, 0u); /* STORED */
    put_le32(zip + off + 14, crc);
    put_le32(zip + off + 18, (uint32_t)xml_len);
    put_le32(zip + off + 22, (uint32_t)xml_len);
    put_le16(zip + off + 26, (uint16_t)name_len);
    memcpy(zip + off + 30, kEntryName, name_len);
    off += local_hdr_len;

    memcpy(zip + off, xml, xml_len);
    off += xml_len;
    uint32_t cd_offset = (uint32_t)off;

    /* Central Directory Header */
    put_le32(zip + off + 0, 0x02014b50u);
    put_le16(zip + off + 4, 20u);
    put_le16(zip + off + 6, 20u);
    put_le16(zip + off + 10, 0u);
    put_le32(zip + off + 16, crc);
    put_le32(zip + off + 20, (uint32_t)xml_len);
    put_le32(zip + off + 24, (uint32_t)xml_len);
    put_le16(zip + off + 28, (uint16_t)name_len);
    put_le32(zip + off + 42, 0u);
    memcpy(zip + off + 46, kEntryName, name_len);
    off += cd_hdr_len;

    /* End of Central Directory */
    put_le32(zip + off + 0, 0x06054b50u);
    put_le16(zip + off + 8, 1u);
    put_le16(zip + off + 10, 1u);
    put_le32(zip + off + 12, (uint32_t)cd_hdr_len);
    put_le32(zip + off + 16, cd_offset);

    BOOL ok = write_all_file(path, zip, total_len);
    free(zip);
    free(xml);
    return ok;
}

static BOOL read_minimal_docx_text(const wchar_t *path, wchar_t *out, size_t out_cap) {
    if (!out || out_cap == 0) return FALSE;
    out[0] = L'\0';
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    DWORD sz = GetFileSize(f, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0 || sz > 524288u) {
        CloseHandle(f);
        return FALSE;
    }
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { CloseHandle(f); return FALSE; }
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, sz, &got, NULL) && got == sz;
    CloseHandle(f);
    if (!ok) { free(buf); return FALSE; }
    buf[sz] = '\0';

    /* Locate <w:t>...</w:t> inside STORED word/document.xml */
    const char *start = NULL;
    const char *end = NULL;
    for (DWORD i = 0; i + 5u <= sz; ++i) {
        if (memcmp(buf + i, "<w:t>", 5) == 0) {
            start = buf + i + 5u;
            break;
        }
    }
    if (start) {
        const char *limit = buf + sz;
        for (const char *p = start; p + 6 <= limit; ++p) {
            if (memcmp(p, "</w:t>", 6) == 0) {
                end = p;
                break;
            }
        }
    }
    if (!start || !end || end < start) {
        free(buf);
        return FALSE;
    }
    int len = (int)(end - start);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, start, len, out, (int)(out_cap - 1u));
    free(buf);
    if (wlen < 0) return FALSE;
    out[wlen] = L'\0';
    return TRUE;
}

static void office_save_doc(HWND hwnd) {
    wchar_t path[MAX_PATH];
    if (!build_task_win_path(L"WV_TASK_DOCS_DIR", L"C:\\wv_docs", L"wv_roundtrip.docx", path, MAX_PATH)) {
        return;
    }
    char utf8[4096];
    if (g_state.corrupt_save) {
        strncpy(utf8, "CORRUPTED_FAKE_SAVE_CONTENT", sizeof(utf8) - 1);
        utf8[sizeof(utf8) - 1] = '\0';
    } else if (g_state.hwnd_edit) {
        wchar_t wbuf[2048];
        int wlen = GetWindowTextW(g_state.hwnd_edit, wbuf, (int)(sizeof(wbuf) / sizeof(wbuf[0])));
        if (wlen < 0) wlen = 0;
        wbuf[wlen] = L'\0';
        int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, utf8, (int)sizeof(utf8), NULL, NULL);
        if (n <= 0) utf8[0] = '\0';
    } else {
        utf8[0] = '\0';
    }
    if (write_minimal_docx(path, utf8)) {
        SetWindowTextW(hwnd, L"WineVerity Office Fixture [saved: wv_roundtrip.docx]");
    }
}

static void office_open_doc(HWND hwnd) {
    if (g_state.wrong_reopen) {
        if (g_state.hwnd_edit) {
            SetWindowTextW(g_state.hwnd_edit, L"WRONG_OTHER_DOCUMENT_CONTENT");
        }
        SetWindowTextW(hwnd, L"WineVerity Office Fixture [reopened: wrong_other.docx]");
        return;
    }
    wchar_t path[MAX_PATH];
    if (!build_task_win_path(L"WV_TASK_DOCS_DIR", L"C:\\wv_docs", L"wv_roundtrip.docx", path, MAX_PATH)) {
        return;
    }
    wchar_t wbuf[2048];
    if (read_minimal_docx_text(path, wbuf, sizeof(wbuf) / sizeof(wbuf[0]))) {
        if (g_state.hwnd_edit) {
            SetWindowTextW(g_state.hwnd_edit, wbuf);
        }
        SetWindowTextW(hwnd, L"WineVerity Office Fixture [reopened: wv_roundtrip.docx]");
    }
}

static void office_export_pdf(HWND hwnd) {
    wchar_t path[MAX_PATH];
    if (!build_task_win_path(L"WV_TASK_DOCS_DIR", L"C:\\wv_docs", L"wv_export.pdf", path, MAX_PATH)) {
        return;
    }
    static const char kValidPdf[] =
        "%PDF-1.4\n"
        "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n"
        "2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\n"
        "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >> endobj\n"
        "trailer << /Root 1 0 R >>\n%%EOF\n";
    static const char kCorruptPdf[] =
        "CORRUPT_NOT_PDF_PAYLOAD_000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000";
    const char *payload = g_state.corrupt_pdf ? kCorruptPdf : kValidPdf;
    if (write_all_file(path, (const unsigned char *)payload, strlen(payload))) {
        SetWindowTextW(hwnd, L"WineVerity Office Fixture [exported]");
    }
}

static void browser_fetch_url(HWND hwnd) {
    if (!g_state.hwnd_url || !g_state.wsa_started) return;
    wchar_t wurl[512];
    int n = GetWindowTextW(g_state.hwnd_url, wurl, (int)(sizeof(wurl) / sizeof(wurl[0])));
    if (n <= 0) return;
    char url[512];
    if (WideCharToMultiByte(CP_UTF8, 0, wurl, -1, url, (int)sizeof(url), NULL, NULL) <= 0) return;

    /* Parse http://127.0.0.1:<port><route> */
    const char *prefix = "http://127.0.0.1:";
    size_t plen = strlen(prefix);
    if (strncmp(url, prefix, plen) != 0) return;
    const char *port_str = url + plen;
    char *slash = strchr(port_str, '/');
    unsigned long port = strtoul(port_str, NULL, 10);
    if (port == 0 || port > 65535u) return;
    const char *route = slash ? slash : "/";

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)port);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        closesocket(s);
        return;
    }

    char req[768];
    int rlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%lu\r\nConnection: close\r\n\r\n",
                        route, port);
    if (rlen > 0 && rlen < (int)sizeof(req)) {
        send(s, req, rlen, 0);
    }

    unsigned char *resp = (unsigned char *)malloc(131072u);
    if (!resp) { closesocket(s); return; }
    size_t total = 0;
    while (total < 131071u) {
        int got = recv(s, (char *)(resp + total), (int)(131071u - total), 0);
        if (got <= 0) break;
        total += (size_t)got;
    }
    resp[total] = 0;
    closesocket(s);

    /* Find header/body boundary */
    const unsigned char *body = NULL;
    size_t body_len = 0;
    for (size_t i = 0; i + 4u <= total; ++i) {
        if (resp[i] == '\r' && resp[i + 1] == '\n' && resp[i + 2] == '\r' && resp[i + 3] == '\n') {
            body = resp + i + 4u;
            body_len = total - (i + 4u);
            break;
        }
    }
    if (body) {
        /* If route ends with .bin or response has attachment, save to WV_TASK_FILES_DIR */
        const char *leaf = strrchr(route, '/');
        leaf = leaf ? (leaf + 1) : route;
        if (strstr((const char *)resp, "Content-Disposition: attachment") != NULL
            || (leaf && strstr(leaf, ".bin") != NULL)) {
            wchar_t wleaf[128];
            if (MultiByteToWideChar(CP_UTF8, 0, leaf, -1, wleaf, 128) > 0) {
                wchar_t out_path[MAX_PATH];
                if (build_task_win_path(L"WV_TASK_FILES_DIR", L"C:\\wv_files", wleaf, out_path, MAX_PATH)) {
                    (void)write_all_file(out_path, body, body_len);
                }
            }
        }
        size_t copy_len = body_len < 240u ? body_len : 240u;
        int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)body, (int)copy_len,
                                     g_state.last_http_body,
                                     (int)(sizeof(g_state.last_http_body) / sizeof(g_state.last_http_body[0]) - 1u));
        if (wn >= 0) g_state.last_http_body[wn] = L'\0';
        InvalidateRect(hwnd, NULL, TRUE);
    }
    free(resp);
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
    if (g_state.listen_sock != INVALID_SOCKET) {
        closesocket(g_state.listen_sock);
        g_state.listen_sock = INVALID_SOCKET;
    }
    if (g_state.wsa_started) {
        WSACleanup();
        g_state.wsa_started = FALSE;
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
    case WM_CREATE: {
        HINSTANCE inst = GetModuleHandleW(NULL);
        if (g_state.mode == MODE_NORMAL) {
            int ping_x = g_state.shift_buttons ? 20 : 20;
            int ping_y = g_state.shift_buttons ? 152 : 64;
            int sec_x  = g_state.shift_buttons ? 280 : 145;
            int sec_y  = g_state.shift_buttons ? 152 : 64;
            CreateWindowW(L"STATIC",
                          L"WineVerity P0 Windows GUI Fixture Ready",
                          WS_CHILD | WS_VISIBLE,
                          20, 20, 400, 24,
                          hwnd, NULL, inst, NULL);
            CreateWindowW(L"BUTTON",
                          L"Ping Action",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          ping_x, ping_y, 115, 32,
                          hwnd, (HMENU)(INT_PTR)ID_BTN_PING, inst, NULL);
            CreateWindowW(L"BUTTON",
                          L"Second Action",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          sec_x, sec_y, 125, 32,
                          hwnd, (HMENU)(INT_PTR)ID_BTN_SECOND, inst, NULL);
            CreateWindowW(L"BUTTON",
                          L"Close",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                          285, 64, 100, 32,
                          hwnd, (HMENU)(INT_PTR)ID_BTN_CLOSE, inst, NULL);
        } else if (g_state.mode == MODE_OFFICE_EDITOR) {
            CreateWindowW(L"STATIC",
                          L"WineVerity Office Document Editor (Ctrl+N/S/W/O/E)",
                          WS_CHILD | WS_VISIBLE,
                          16, 12, 560, 22,
                          hwnd, NULL, inst, NULL);
            g_state.hwnd_edit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                16, 42, 560, 280,
                hwnd, (HMENU)(INT_PTR)ID_EDIT_DOC, inst, NULL);
            CreateWindowW(L"BUTTON", L"Apply Bold",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          16, 334, 110, 28,
                          hwnd, (HMENU)(INT_PTR)ID_BTN_PING, inst, NULL);
            SetFocus(g_state.hwnd_edit);
        } else if (g_state.mode == MODE_BROWSER_MOCK) {
            g_state.tab_count = 1;
            CreateWindowW(L"STATIC", L"URL:", WS_CHILD | WS_VISIBLE,
                          16, 16, 40, 22, hwnd, NULL, inst, NULL);
            g_state.hwnd_url = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"about:blank",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                60, 14, 480, 26,
                hwnd, (HMENU)(INT_PTR)ID_EDIT_URL, inst, NULL);
            wcsncpy(g_state.last_http_body, L"WineVerity Browser Ready", 511);
        } else if (g_state.mode == MODE_LOGIN_DIALOG) {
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
    }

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
            } else if (g_state.mode == MODE_BROWSER_MOCK) {
                HBRUSH card = CreateSolidBrush(RGB(255, 255, 255));
                RECT bodyRc = {16, 54, rc.right - 16, rc.bottom - 16};
                FillRect(hdc, &bodyRc, card);
                DeleteObject(card);
                HBRUSH banner = CreateSolidBrush(RGB(36, 120, 200));
                RECT banRc = {24, 62, rc.right - 24, 96};
                FillRect(hdc, &banRc, banner);
                DeleteObject(banner);
                SetBkMode(hdc, TRANSPARENT);
                RECT txtRc = {28, 110, rc.right - 28, rc.bottom - 24};
                DrawTextW(hdc, g_state.last_http_body, -1, &txtRc, DT_LEFT | DT_WORDBREAK);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SETFOCUS:
        if (g_state.mode == MODE_OFFICE_EDITOR && g_state.hwnd_edit) {
            SetFocus(g_state.hwnd_edit);
            return 0;
        }
        break;

    case WM_COMMAND:
        if (LOWORD(wparam) == ID_BTN_CLOSE || LOWORD(wparam) == ID_MENU_FILE_EXIT) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        if (LOWORD(wparam) == ID_BTN_PING || LOWORD(wparam) == ID_BTN_SECOND || LOWORD(wparam) == ID_MENU_FILE_STATUS) {
            if (LOWORD(wparam) == ID_BTN_PING && g_state.noop_ping) {
                return 0;
            }
            g_state.click_count += 1;
            if (LOWORD(wparam) == ID_BTN_SECOND) {
                g_state.second_click_count += 1;
            }
            wchar_t status[160];
            _snwprintf(status, sizeof(status) / sizeof(status[0]),
                       L"%ls [clicks=%lu, second=%lu]",
                       g_state.title,
                       (unsigned long)g_state.click_count,
                       (unsigned long)g_state.second_click_count);
            status[(sizeof(status) / sizeof(status[0])) - 1] = L'\0';
            SetWindowTextW(hwnd, status);
            if (g_state.crash_after_clicks > 0
                && g_state.click_count >= g_state.crash_after_clicks) {
                ExitProcess(139u);
            }
            if (!g_state.hang_triggered
                && g_state.hang_after_clicks > 0
                && g_state.click_count >= g_state.hang_after_clicks) {
                g_state.hang_triggered = TRUE;
                Sleep(15000);
            }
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
        if (g_state.mode != MODE_OFFICE_EDITOR && g_state.mode != MODE_BROWSER_MOCK && wparam == VK_RETURN) {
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
    g_state.listen_sock = INVALID_SOCKET;
    wcsncpy(g_state.title, L"ExeHarbor P0 Windows fixture",
            (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
    wcsncpy(g_state.splash_title, L"WineVerity Startup Banner",
            (sizeof(g_state.splash_title) / sizeof(g_state.splash_title[0])) - 1);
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
        } else if (wcscmp(argv[i], L"--office-editor") == 0) {
            g_state.mode = MODE_OFFICE_EDITOR;
            wcsncpy(g_state.title, L"WineVerity Office Fixture",
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
        } else if (wcscmp(argv[i], L"--unicode-edit") == 0) {
            g_state.mode = MODE_OFFICE_EDITOR;
            wcsncpy(g_state.title, L"WineVerity Unicode Edit",
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
        } else if (wcscmp(argv[i], L"--self-close-hotkey") == 0) {
            g_state.self_close_hotkey = TRUE;
        } else if (wcscmp(argv[i], L"--no-new-doc") == 0) {
            g_state.no_new_doc = TRUE;
        } else if (wcscmp(argv[i], L"--splash") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 60000u, &g_state.splash_ms);
        } else if (wcscmp(argv[i], L"--splash-title") == 0 && i + 1 < argc) {
            wcsncpy(g_state.splash_title, argv[++i],
                    (sizeof(g_state.splash_title) / sizeof(g_state.splash_title[0])) - 1);
            g_state.splash_title[(sizeof(g_state.splash_title) / sizeof(g_state.splash_title[0])) - 1] = L'\0';
        } else if (wcscmp(argv[i], L"--crash-after-clicks") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 10000u, &g_state.crash_after_clicks);
        } else if (wcscmp(argv[i], L"--browser-mock") == 0) {
            g_state.mode = MODE_BROWSER_MOCK;
            wcsncpy(g_state.title, L"WineVerity Browser Fixture",
                    (sizeof(g_state.title) / sizeof(g_state.title[0])) - 1);
        } else if (wcscmp(argv[i], L"--corrupt-save") == 0) {
            g_state.corrupt_save = TRUE;
        } else if (wcscmp(argv[i], L"--corrupt-pdf") == 0) {
            g_state.corrupt_pdf = TRUE;
        } else if (wcscmp(argv[i], L"--service-listen") == 0) {
            g_state.service_listen = TRUE;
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
        } else if (wcscmp(argv[i], L"--profile-menu") == 0) {
            g_state.profile_menu = TRUE;
        } else if (wcscmp(argv[i], L"--no-close") == 0) {
            g_state.no_close = TRUE;
        } else if (wcscmp(argv[i], L"--no-reopen") == 0) {
            g_state.no_reopen = TRUE;
        } else if (wcscmp(argv[i], L"--wrong-reopen") == 0) {
            g_state.wrong_reopen = TRUE;
        } else if (wcscmp(argv[i], L"--drop-first-copy") == 0) {
            g_state.drop_first_copy = TRUE;
        } else if (wcscmp(argv[i], L"--noop-ping") == 0) {
            g_state.noop_ping = TRUE;
        } else if (wcscmp(argv[i], L"--shift-buttons") == 0) {
            g_state.shift_buttons = TRUE;
        } else if (wcscmp(argv[i], L"--hang-after-clicks") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 10000u, &g_state.hang_after_clicks);
        } else if (wcscmp(argv[i], L"--hang-after-hotkeys") == 0 && i + 1 < argc) {
            (void)parse_u32_bounded(argv[++i], 10000u, &g_state.hang_after_hotkeys);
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
    /* Optional runtime fault/layout injection env vars (keeps .deb payload SHA-256 identical for Wine parity tests) */
    wchar_t env_buf[64];
    if (GetEnvironmentVariableW(L"WV_FIXTURE_SHIFT_BUTTONS", env_buf, 64) > 0 && wcscmp(env_buf, L"1") == 0) {
        g_state.shift_buttons = TRUE;
    }
    if (GetEnvironmentVariableW(L"WV_FIXTURE_DROP_FIRST_COPY", env_buf, 64) > 0 && wcscmp(env_buf, L"1") == 0) {
        g_state.drop_first_copy = TRUE;
    }
    if (GetEnvironmentVariableW(L"WV_FIXTURE_NOOP_PING", env_buf, 64) > 0 && wcscmp(env_buf, L"1") == 0) {
        g_state.noop_ping = TRUE;
    }
    if (GetEnvironmentVariableW(L"WV_FIXTURE_HANG_AFTER_CLICKS", env_buf, 64) > 0) {
        DWORD v = 0;
        if (parse_u32_bounded(env_buf, 10000u, &v)) g_state.hang_after_clicks = v;
    }
    if (GetEnvironmentVariableW(L"WV_FIXTURE_HANG_AFTER_HOTKEYS", env_buf, 64) > 0) {
        DWORD v = 0;
        if (parse_u32_bounded(env_buf, 10000u, &v)) g_state.hang_after_hotkeys = v;
    }
    if (GetEnvironmentVariableW(L"WV_FIXTURE_SPLASH_MS", env_buf, 64) > 0) {
        DWORD v = 0;
        if (parse_u32_bounded(env_buf, 60000u, &v)) g_state.splash_ms = v;
    }
    if (GetEnvironmentVariableW(L"WV_FIXTURE_CRASH_AFTER_CLICKS", env_buf, 64) > 0) {
        DWORD v = 0;
        if (parse_u32_bounded(env_buf, 10000u, &v)) g_state.crash_after_clicks = v;
    }
}

static LRESULT CALLBACK splash_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_CREATE:
        SetTimer(hwnd, ID_TIMER_SPLASH_TRANSITION, g_state.splash_ms, NULL);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(24, 118, 72));
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);
        HBRUSH card = CreateSolidBrush(RGB(255, 255, 255));
        RECT inner = {24, 24, rc.right - 24, rc.bottom - 24};
        FillRect(hdc, &inner, card);
        DeleteObject(card);
        SetBkMode(hdc, TRANSPARENT);
        RECT trc = {36, 92, rc.right - 36, 156};
        DrawTextW(hdc, g_state.splash_title, -1, &trc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wparam == ID_TIMER_SPLASH_TRANSITION) {
            KillTimer(hwnd, ID_TIMER_SPLASH_TRANSITION);
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER_SPLASH_TRANSITION);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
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

    if (g_state.mode == MODE_BROWSER_MOCK || g_state.service_listen) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            g_state.wsa_started = TRUE;
        }
    }

    if (g_state.service_listen && g_state.wsa_started) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s != INVALID_SOCKET) {
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = 0;
            if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(s, 4) == 0) {
                g_state.listen_sock = s;
            } else {
                closesocket(s);
            }
        }
    }

    if (g_state.delay_ms > 0) {
        Sleep(g_state.delay_ms);
    }

    if (g_state.high_cpu) {
        g_state.cpu_thread = CreateThread(NULL, 0, cpu_burn_proc, NULL, 0, NULL);
    }

    if (g_state.splash_ms > 0) {
        WNDCLASSW swc;
        memset(&swc, 0, sizeof(swc));
        swc.lpfnWndProc = splash_wnd_proc;
        swc.hInstance = inst;
        swc.lpszClassName = L"WineVerityFixtureSplash";
        swc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        if (RegisterClassW(&swc)) {
            HWND shwnd = CreateWindowExW(WS_EX_TOPMOST,
                                         swc.lpszClassName,
                                         g_state.splash_title,
                                         WS_POPUP | WS_BORDER | WS_VISIBLE,
                                         200, 180, 400, 248,
                                         NULL, NULL, inst, NULL);
            if (shwnd) {
                ShowWindow(shwnd, SW_SHOW);
                UpdateWindow(shwnd);
                MSG smsg;
                while (GetMessageW(&smsg, NULL, 0, 0) > 0) {
                    TranslateMessage(&smsg);
                    DispatchMessageW(&smsg);
                }
            }
        }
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
    if ((g_state.mode == MODE_NORMAL || g_state.mode == MODE_OFFICE_EDITOR)
        && !g_state.broken_menu && !g_state.corner_indicator) {
        hMenuBar = CreateMenu();
        HMENU hDropMenu = CreatePopupMenu();
        if (hMenuBar && hDropMenu) {
            BOOL ok = FALSE;
            if (g_state.format_menu) {
                ok = AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"&Font...")
                     && AppendMenuW(hDropMenu, MF_SEPARATOR, 0, NULL)
                     && AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"&Paragraph...")
                     && AppendMenuW(hMenuBar, MF_POPUP, (UINT_PTR)hDropMenu, L"&Format");
            } else if (g_state.profile_menu) {
                ok = AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"Re&new membership")
                     && AppendMenuW(hDropMenu, MF_SEPARATOR, 0, NULL)
                     && AppendMenuW(hDropMenu, MF_STRING, ID_MENU_FILE_STATUS, L"&Settings")
                     && AppendMenuW(hMenuBar, MF_POPUP, (UINT_PTR)hDropMenu, L"Pro&file");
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

    int width = (g_state.mode == MODE_SPLASH_EXIT) ? 260
              : (g_state.splash_ms > 0) ? 800
              : (g_state.mode == MODE_OFFICE_EDITOR || g_state.mode == MODE_BROWSER_MOCK) ? 620 : 460;
    int height = (g_state.mode == MODE_SPLASH_EXIT) ? 140
               : (g_state.splash_ms > 0) ? 600
               : (g_state.mode == MODE_OFFICE_EDITOR || g_state.mode == MODE_BROWSER_MOCK) ? 430 : 260;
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
        if (msg.message == WM_KEYDOWN) {
            BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (g_state.self_close_hotkey && ctrl && shift && msg.wParam == 'Q') {
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
                continue;
            }
            if (g_state.mode == MODE_OFFICE_EDITOR && ctrl) {
                if (msg.wParam == 'A') {
                    if (g_state.hwnd_edit) {
                        SetFocus(g_state.hwnd_edit);
                        SendMessageW(g_state.hwnd_edit, EM_SETSEL, 0, -1);
                    }
                    continue;
                }
                if (msg.wParam == 'C' && g_state.drop_first_copy && !g_state.dropped_first_copy) {
                    g_state.dropped_first_copy = TRUE;
                    continue;
                }
                if (msg.wParam == 'N') {
                    if (!g_state.no_new_doc) {
                        if (g_state.hwnd_edit) {
                            SetWindowTextW(g_state.hwnd_edit, L"");
                            SetFocus(g_state.hwnd_edit);
                        }
                        SetWindowTextW(hwnd, L"WineVerity Office Fixture [new]");
                    }
                    continue;
                }
                if (msg.wParam == 'S') {
                    office_save_doc(hwnd);
                    continue;
                }
                if (msg.wParam == 'W') {
                    if (!g_state.no_close) {
                        if (g_state.hwnd_edit) SetWindowTextW(g_state.hwnd_edit, L"");
                        SetWindowTextW(hwnd, L"WineVerity Office Fixture [closed]");
                    }
                    continue;
                }
                if (msg.wParam == 'O') {
                    if (!g_state.no_reopen) {
                        office_open_doc(hwnd);
                    }
                    continue;
                }
                if (msg.wParam == 'E') {
                    office_export_pdf(hwnd);
                    continue;
                }
                if (msg.wParam == 'B' || msg.wParam == 'I' || msg.wParam == 'U') {
                    g_state.hotkey_count += 1;
                    wchar_t st[128];
                    _snwprintf(st, sizeof(st) / sizeof(st[0]),
                               L"%ls [fmt=%lu]", g_state.title, (unsigned long)g_state.hotkey_count);
                    st[(sizeof(st) / sizeof(st[0])) - 1] = L'\0';
                    SetWindowTextW(hwnd, st);
                    if (!g_state.hang_triggered
                        && g_state.hang_after_hotkeys > 0
                        && g_state.hotkey_count >= g_state.hang_after_hotkeys) {
                        g_state.hang_triggered = TRUE;
                        Sleep(15000);
                    }
                    continue;
                }
            } else if (g_state.mode == MODE_BROWSER_MOCK) {
                if (ctrl && msg.wParam == 'L') {
                    if (g_state.hwnd_url) {
                        SetFocus(g_state.hwnd_url);
                        SendMessageW(g_state.hwnd_url, EM_SETSEL, 0, -1);
                    }
                    continue;
                }
                if (ctrl && msg.wParam == 'T') {
                    g_state.tab_count += 1;
                    continue;
                }
                if (ctrl && msg.wParam == 'W') {
                    if (g_state.tab_count > 1) g_state.tab_count -= 1;
                    continue;
                }
                if (msg.wParam == VK_RETURN && g_state.hwnd_url) {
                    browser_fetch_url(hwnd);
                    continue;
                }
            } else if (g_state.mode != MODE_OFFICE_EDITOR && g_state.mode != MODE_BROWSER_MOCK
                       && msg.wParam == VK_RETURN) {
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    release_resources();
    return 0;
}
