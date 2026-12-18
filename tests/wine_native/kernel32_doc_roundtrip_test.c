/*
 * Wine-format unit test for kernel32 UTF-8 Chinese document write/flush/close/reopen/readback
 * and user32 Unicode clipboard readback (zero target application dependency).
 * Compatible with upstream dlls/kernel32/tests/file.c.
 */
#define UNICODE
#define _UNICODE
#include <string.h>
#include <windows.h>
#include "wine/test.h"

static void test_utf8_doc_roundtrip(void) {
    WCHAR temp_dir[MAX_PATH];
    WCHAR file_path[MAX_PATH];
    /* UTF-8 bytes for "WineVerity中文验证-UNIT-TOKEN-2026" */
    const unsigned char utf8_token[] = {
        'W','i','n','e','V','e','r','i','t','y',
        0xE4,0xB8,0xAD, 0xE6,0x96,0x87, 0xE9,0xAA,0x8C, 0xE8,0xAF,0x81,
        '-','U','N','I','T','-','T','O','K','E','N','-','2','0','2','6'
    };
    const DWORD token_len = (DWORD)sizeof(utf8_token);
    unsigned char read_buf[128];
    DWORD written = 0, read_bytes = 0;
    HANDLE hf;

    ok(GetTempPathW(MAX_PATH, temp_dir) > 0, "GetTempPathW failed: %lu\n", GetLastError());
    ok(GetTempFileNameW(temp_dir, L"wvt", 0, file_path) != 0, "GetTempFileNameW failed: %lu\n", GetLastError());

    hf = CreateFileW(file_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    ok(hf != INVALID_HANDLE_VALUE, "CreateFileW(write) failed: %lu\n", GetLastError());
    if (hf == INVALID_HANDLE_VALUE) return;

    ok(WriteFile(hf, utf8_token, token_len, &written, NULL), "WriteFile failed: %lu\n", GetLastError());
    ok(written == token_len, "WriteFile wrote %lu bytes, expected %lu\n", written, token_len);
    ok(FlushFileBuffers(hf), "FlushFileBuffers failed: %lu\n", GetLastError());
    ok(CloseHandle(hf), "CloseHandle(write) failed: %lu\n", GetLastError());

    /* Reopen strictly from disk and verify exact UTF-8 byte sequence */
    hf = CreateFileW(file_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    ok(hf != INVALID_HANDLE_VALUE, "CreateFileW(reopen) failed: %lu\n", GetLastError());
    if (hf == INVALID_HANDLE_VALUE) {
        DeleteFileW(file_path);
        return;
    }

    ZeroMemory(read_buf, sizeof(read_buf));
    ok(ReadFile(hf, read_buf, sizeof(read_buf), &read_bytes, NULL), "ReadFile failed: %lu\n", GetLastError());
    ok(read_bytes == token_len, "ReadFile read %lu bytes, expected %lu\n", read_bytes, token_len);
    ok(memcmp(read_buf, utf8_token, token_len) == 0, "Reopened UTF-8 Chinese token content mismatch\n");
    ok(CloseHandle(hf), "CloseHandle(read) failed: %lu\n", GetLastError());
    ok(DeleteFileW(file_path), "DeleteFileW cleanup failed: %lu\n", GetLastError());
}

static void test_unicode_clipboard_readback(void) {
    /* UTF-16LE for "WineVerity中文验证" */
    const WCHAR expected[] = {
        'W','i','n','e','V','e','r','i','t','y',
        0x4E2D, 0x6587, 0x9A8C, 0x8BC1, 0
    };
    const SIZE_T bytes = sizeof(expected);
    HGLOBAL hmem, hgot;
    WCHAR *dst;
    const WCHAR *got;

    if (!OpenClipboard(NULL)) {
        win_skip("OpenClipboard unavailable in current desktop session (%lu)\n", GetLastError());
        return;
    }
    ok(EmptyClipboard(), "EmptyClipboard failed: %lu\n", GetLastError());
    hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    ok(hmem != NULL, "GlobalAlloc failed\n");
    if (hmem) {
        dst = (WCHAR *)GlobalLock(hmem);
        ok(dst != NULL, "GlobalLock failed\n");
        if (dst) {
            memcpy(dst, expected, bytes);
            GlobalUnlock(hmem);
            ok(SetClipboardData(CF_UNICODETEXT, hmem) != NULL, "SetClipboardData failed: %lu\n", GetLastError());
        }
    }
    CloseClipboard();

    ok(OpenClipboard(NULL), "Re-OpenClipboard failed: %lu\n", GetLastError());
    hgot = GetClipboardData(CF_UNICODETEXT);
    ok(hgot != NULL, "GetClipboardData(CF_UNICODETEXT) returned NULL\n");
    if (hgot) {
        got = (const WCHAR *)GlobalLock(hgot);
        ok(got != NULL, "GlobalLock(got) failed\n");
        if (got) {
            ok(lstrcmpW(got, expected) == 0, "Unicode Chinese clipboard text mismatch\n");
            GlobalUnlock(hgot);
        }
    }
    CloseClipboard();
}

START_TEST(doc_roundtrip) {
    test_utf8_doc_roundtrip();
    test_unicode_clipboard_readback();
}
