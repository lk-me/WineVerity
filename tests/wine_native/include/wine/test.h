/*
 * Standalone Wine-compatible test.h shim for building WineVerity native C tests
 * outside the full Wine build tree while keeping 100% source compatibility with
 * upstream Wine dlls/<mod>/tests/ (START_TEST, ok, win_skip, trace, todo_wine).
 */
#ifndef __WINE_WINE_TEST_H
#define __WINE_WINE_TEST_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static int winetest_successes = 0;
static int winetest_failures = 0;
static int winetest_skipped = 0;
static int winetest_todo_successes = 0;
static int winetest_todo_failures = 0;
static int winetest_todo_level = 0;
static const char *winetest_current_name = "test";

static void winetest_ok(int condition, const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (winetest_todo_level > 0) {
        if (condition) {
            winetest_todo_failures++;
            fprintf(stdout, "%s:%d: Test succeeded inside todo block: ", file, line);
            vfprintf(stdout, fmt, ap);
        } else {
            winetest_todo_successes++;
        }
    } else {
        if (condition) {
            winetest_successes++;
        } else {
            winetest_failures++;
            fprintf(stdout, "%s:%d: Test failed: ", file, line);
            vfprintf(stdout, fmt, ap);
        }
    }
    va_end(ap);
}

static inline void winetest_trace(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stdout, "%s:%d: ", file, line);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
}

static inline void winetest_skip(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    winetest_skipped++;
    fprintf(stdout, "%s:%d: Tests skipped: ", file, line);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
}

#define ok(cond, ...) winetest_ok((cond) != 0, __FILE__, __LINE__, __VA_ARGS__)
#define trace(...) winetest_trace(__FILE__, __LINE__, __VA_ARGS__)
#define win_skip(...) winetest_skip(__FILE__, __LINE__, __VA_ARGS__)
#define todo_wine for (winetest_todo_level++; winetest_todo_level > 0; winetest_todo_level--)

#define START_TEST(name) \
    static void func_##name(void); \
    int main(void) { \
        winetest_current_name = #name; \
        func_##name(); \
        fprintf(stdout, "%s: %d tests executed (%d marked as todo, %d %s), %d skipped.\n", \
                winetest_current_name, \
                winetest_successes + winetest_failures + winetest_todo_successes + winetest_todo_failures, \
                winetest_todo_successes, \
                winetest_failures + winetest_todo_failures, \
                (winetest_failures + winetest_todo_failures) == 1 ? "failure" : "failures", \
                winetest_skipped); \
        fflush(stdout); \
        return (winetest_failures + winetest_todo_failures) ? 1 : 0; \
    } \
    static void func_##name(void)

#endif /* __WINE_WINE_TEST_H */
