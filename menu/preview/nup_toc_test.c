// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host tests for loader/runtime/nup_toc.h, the loader's holding of a NUP file's table of contents to its own size: what a
// well-formed one passes, and what a forged one does not. Built and run on a PC via `make nuptoctest` (no console or
// external files needed).
//
// The table is put in memory of exactly its own size, so that a place taken past its end is a fault the sanitizer sees.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nup_toc.h"

static int failed;
static void check(const char *what, int got, int want) {
    if (got != want) printf("FAILED: %s (got %d, wanted %d)\n", what, got, want), failed++;
}

static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }
static void w64(uint8_t *p, uint64_t v) { w32(p, (uint32_t)v), w32(p + 4, (uint32_t)(v >> 32)); }

// Where the one folder, the one file and the pool of the table made below are.
#define DIRS_AT 0x70
#define FILES_AT 0x88
#define CHILDREN_AT 0xD8
#define POOL_AT 0xDC
#define POOL_SIZE 2

// One package, one folder holding one file, a pool of two names ("a" for the folder, "f" for the file). The caller is given
// the whole table to change as it likes.
static uint8_t *make_toc(uint64_t *size) {
    *size = POOL_AT + POOL_SIZE;
    uint8_t *t = malloc(*size);  // (exactly its size: nothing of any other allocation lies beside it)
    memset(t, 0, *size);
    memcpy(t, "TOC\x01", 4);
    w32(t + 4, 1);              // one package
    w64(t + 8, 1);              // one folder
    w64(t + 16, 1);             // one file
    w64(t + 24, POOL_AT);       // the pool
    w64(t + 32, POOL_SIZE);
    uint8_t *d = t + DIRS_AT;
    w32(d, 0), w32(d + 4, 1), w32(d + 8, 0), w32(d + 12, 1);  // "a", its first child, one child
    uint8_t *f = t + FILES_AT;
    w32(f, 1), w32(f + 4, 1);  // "f"
    w32(t + CHILDREN_AT, 1);   // the file (number 1: the folders' count is 1)
    t[POOL_AT] = 'a', t[POOL_AT + 1] = 'f';
    return t;
}

// The layout of the table as made, for the checks of its entries.
static const Nx2NupLayout made = {DIRS_AT, FILES_AT, CHILDREN_AT, POOL_AT, POOL_SIZE, 1, 1};

// A table with one 64-bit field of its header changed: is it refused?
static void header(const char *what, uint64_t at, uint64_t value) {
    uint64_t size;
    Nx2NupLayout l;
    uint8_t *t = make_toc(&size);
    w64(t + at, value);
    check(what, nx2_nup_layout(t, size, 1, &l), -1);
    free(t);
}

// A table with one 32-bit field of its entries changed: are its entries refused?
static void entry(const char *what, uint64_t at, uint32_t value) {
    uint64_t size;
    uint8_t *t = make_toc(&size);
    w32(t + at, value);
    check(what, nx2_nup_entries_ok(t, size, &made), -1);
    free(t);
}

int main(void) {
    uint64_t size;
    Nx2NupLayout l;

    // as written
    uint8_t *t = make_toc(&size);
    check("a well-formed table has a layout", nx2_nup_layout(t, size, 1, &l), 0);
    check("its folders are where it says", l.dirs_at == DIRS_AT, 1);
    check("its files are where it says", l.files_at == FILES_AT, 1);
    check("its children are where it says", l.children_at == CHILDREN_AT, 1);
    check("its pool is where it says", l.pool_at == POOL_AT && l.pool_size == POOL_SIZE, 1);
    check("its entries hold", nx2_nup_entries_ok(t, size, &l), 0);
    free(t);

    // the counts: 0x18 * 2^61 and 0x50 * 2^59 are 0 again, and the sums that were the only check passed
    header("2^61 folders are refused", 8, 1ull << 61);
    header("2^59 files are refused", 16, 1ull << 59);
    header("the most folders that wrap are refused", 8, UINT64_MAX / 0x18);
    header("the most files that wrap are refused", 16, UINT64_MAX / 0x50);
    header("one folder more than the table holds is refused", 8, 2);
    header("one file more than the table holds is refused", 16, 2);
    header("2^64 - 1 folders are refused", 8, UINT64_MAX);
    header("2^64 - 1 files are refused", 16, UINT64_MAX);

    // the pool: a place and a size whose sum wraps
    t = make_toc(&size);
    w64(t + 24, UINT64_MAX - 0xFF), w64(t + 32, 0x200);
    check("a pool that starts before the table is refused", nx2_nup_layout(t, size, 1, &l), -1);
    free(t);
    t = make_toc(&size);
    w64(t + 24, size - 1), w64(t + 32, 2);
    check("a pool one byte too long is refused", nx2_nup_layout(t, size, 1, &l), -1);
    free(t);
    header("a pool of 2^64 - 1 bytes is refused", 32, UINT64_MAX);
    header("a pool that starts past the table is refused", 24, UINT64_MAX);

    // the packages: 0, and more than 64. (A table with 64 packages in it and then one with 65, both large enough to hold them:
    //  what refuses the 65 is the count, not the table's size.)
    {
        const uint64_t for_packages = 0x30 + 0x40ull * 65 + 0x100;
        uint8_t *b = calloc(1, for_packages);
        memcpy(b, "TOC\x01", 4);
        w64(b + 8, 0), w64(b + 16, 0), w64(b + 24, 0), w64(b + 32, 0);
        check("64 packages are had", nx2_nup_layout(b, for_packages, 64, &l), 0);
        check("65 packages are refused", nx2_nup_layout(b, for_packages, 65, &l), -1);
        check("2^32 - 1 packages are refused", nx2_nup_layout(b, for_packages, UINT32_MAX, &l), -1);
        free(b);
        // a table that says one package but has no room for one
        uint8_t small[0x30];
        memset(small, 0, sizeof small);
        memcpy(small, "TOC\x01", 4);
        check("one package in a table of 0x30 bytes is refused", nx2_nup_layout(small, sizeof small, 1, &l), -1);
        check("no package is refused", nx2_nup_layout(small, sizeof small, 0, &l), -1);
    }

    // the entries, once the layout holds
    entry("a folder's name outside the pool is refused", DIRS_AT, 3);
    entry("a folder's name one byte too long is refused", DIRS_AT + 4, 3);
    entry("a folder's name of 2^32 - 1 bytes is refused", DIRS_AT + 4, UINT32_MAX);
    entry("a folder's first child outside the table is refused", DIRS_AT + 8, 1);
    entry("a folder's child count past the table is refused", DIRS_AT + 12, 2);
    entry("a child that is no node is refused", CHILDREN_AT, 2);
    entry("a child of 2^32 - 1 is refused", CHILDREN_AT, UINT32_MAX);
    entry("a file's name outside the pool is refused", FILES_AT, 3);
    entry("a file's name one byte too long is refused", FILES_AT + 4, 2);
    entry("a file's name of 2^32 - 1 bytes is refused", FILES_AT + 4, UINT32_MAX);

    // a folder that claims a child past the table, with no other claim to catch it: its first child alone is out of the table
    // (the table has room for one child, and the folder says its first is the third)
    t = make_toc(&size);
    w32(t + DIRS_AT + 8, 2), w32(t + DIRS_AT + 12, 0);
    check("a folder's first child outside the table is refused, with no child counted", nx2_nup_entries_ok(t, size, &made), -1);
    free(t);

    // what the folders claim of the children table, taken together: each may claim all of it, and the sum is held to it.
    // (The table holds two children: what is left of it after them, the pool, is two bytes, so there is no more room for any.)
    {
        const uint64_t dirs_at = DIRS_AT, children_at = dirs_at + 0x18 * 2, pool_at = children_at + 8, big = pool_at + 2;
        uint8_t *b = calloc(1, big);
        memcpy(b, "TOC\x01", 4);
        w32(b + 4, 1), w64(b + 8, 2), w64(b + 16, 0), w64(b + 24, pool_at), w64(b + 32, 2);
        for (uint64_t k = 0; k < 2; k++) {
            uint8_t *d = b + dirs_at + 0x18 * k;
            w32(d, 0), w32(d + 4, 1), w32(d + 8, 0), w32(d + 12, 2);  // (each: the two children there are)
        }
        Nx2NupLayout two = {dirs_at, dirs_at + 0x18 * 2, children_at, pool_at, 2, 2, 0};
        check("two folders that each claim the whole children table are refused", nx2_nup_entries_ok(b, big, &two), -1);
        w32(b + dirs_at + 12, 1);  // (one of them claims one child, the other still the two)
        check("two folders that claim three children of two are refused", nx2_nup_entries_ok(b, big, &two), -1);
        w32(b + dirs_at + 0x18 + 12, 1);
        check("two folders that claim two children of two are had", nx2_nup_entries_ok(b, big, &two), 0);
        free(b);
    }

    // a table of no folders and no files is a table all the same
    t = make_toc(&size);
    w64(t + 8, 0), w64(t + 16, 0);
    check("no folder and no file has a layout", nx2_nup_layout(t, size, 1, &l), 0);
    check("no folder and no file has entries that hold", nx2_nup_entries_ok(t, size, &l), 0);
    free(t);

    // every count, as large as it can be while the layout still holds: none is a place past the end
    for (uint64_t folders = 0; folders < 4; folders++)
        for (uint64_t files = 0; files < 4; files++) {
            const uint64_t dirs_at = DIRS_AT, files_at = dirs_at + 0x18 * folders, children_at = files_at + 0x50 * files;
            const uint64_t pool_at = children_at + 0x10000, pool_size = 4 * (folders * 8 + files), big = pool_at + pool_size;
            uint8_t *b = calloc(1, big);
            memcpy(b, "TOC\x01", 4);
            w32(b + 4, 1), w64(b + 8, folders), w64(b + 16, files), w64(b + 24, pool_at), w64(b + 32, pool_size);
            for (uint64_t k = 0; k < folders; k++) {
                uint8_t *d = b + dirs_at + 0x18 * k;
                w32(d, 0), w32(d + 4, 1), w32(d + 8, (uint32_t)(k * 8)), w32(d + 12, 0);  // (a name in the pool, no child)
            }
            for (uint64_t k = 0; k < files; k++) w32(b + files_at + 0x50 * k, 0), w32(b + files_at + 0x50 * k + 4, 1);
            if (nx2_nup_layout(b, big, 1, &l)) {
                printf("FAILED: %llu folders and %llu files: no layout\n", (unsigned long long)folders, (unsigned long long)files), failed++;
            } else if (nx2_nup_entries_ok(b, big, &l)) {
                printf("FAILED: %llu folders and %llu files: entries said not to hold\n", (unsigned long long)folders, (unsigned long long)files), failed++;
            } else if (l.children_at != children_at || l.files_at != files_at || l.pool_at != pool_at) {
                printf("FAILED: %llu folders and %llu files: a table is not where it was put\n", (unsigned long long)folders, (unsigned long long)files), failed++;
            }
            free(b);
        }

    // each table at its last byte, and one row past it: a row size that is not the row's takes the next table for this one
    // (folders of 0x18 bytes counted as 0x10, files of 0x50 as 0x40), and the table is read past its end. Every table that has
    // a layout is checked for what a layout must hold, whatever it says.
    for (uint64_t folders = 0; folders <= 5; folders++)
        for (uint64_t files = 0; files <= 5; files++)
            for (uint64_t slack = 0; slack <= 2; slack++) {
                const uint64_t dirs_at = DIRS_AT, files_at = dirs_at + 0x18 * folders, children_at = files_at + 0x50 * files;
                const uint64_t pool_at = children_at + 4 * (folders + files), pool_size = 2 * (folders + files);
                const uint64_t size = pool_at + pool_size + slack;
                uint8_t *b = calloc(1, size);
                memcpy(b, "TOC\x01", 4);
                w32(b + 4, 1), w64(b + 8, folders), w64(b + 16, files), w64(b + 24, pool_at), w64(b + 32, pool_size);
                for (uint64_t k = 0; k < folders; k++) {
                    uint8_t *d = b + dirs_at + 0x18 * k;
                    w32(d, 0), w32(d + 4, 1), w32(d + 8, 0), w32(d + 12, 1);  // (its one child, at the first row)
                }
                for (uint64_t k = 0; k < files; k++) w32(b + files_at + 0x50 * k, 0), w32(b + files_at + 0x50 * k + 4, 1);
                if (!nx2_nup_layout(b, size, 1, &l)) {
                    // what a layout must hold: every table inside the table of contents, one after the other, each of its size
                    const uint64_t dirs_end = l.dirs_at + 0x18 * l.ndirs, files_end = l.files_at + 0x50 * l.nfiles;
                    if (l.dirs_at != dirs_at || l.files_at != dirs_end || l.children_at != files_end || l.pool_at != pool_at) {
                        printf("FAILED: %llu folders, %llu files, %llu spare: a table is not where the one before it ends\n", (unsigned long long)folders, (unsigned long long)files, (unsigned long long)slack), failed++;
                    } else if (l.children_at > size || l.pool_at > size || l.pool_size > size - l.pool_at) {
                        printf("FAILED: %llu folders, %llu files, %llu spare: a table lies past the end\n", (unsigned long long)folders, (unsigned long long)files, (unsigned long long)slack), failed++;
                    } else if (nx2_nup_entries_ok(b, size, &l)) {
                        printf("FAILED: %llu folders, %llu files, %llu spare: entries said not to hold\n", (unsigned long long)folders, (unsigned long long)files, (unsigned long long)slack), failed++;
                    }
                }
                free(b);
            }

    // one folder more than a table of exactly that size can hold: the row size is the only thing that says so
    {
        const uint64_t one = DIRS_AT + 0x18 + 0x50 + 4 + 2;  // (one folder, one file, their children, the pool)
        uint8_t *b = calloc(1, one);
        memcpy(b, "TOC\x01", 4);
        w32(b + 4, 1), w64(b + 8, 2), w64(b + 16, 1), w64(b + 24, DIRS_AT + 0x18 + 0x50 + 4), w64(b + 32, 2);
        check("two folders in a table that holds one are refused", nx2_nup_layout(b, one, 1, &l), -1);
        free(b);
        b = calloc(1, one);
        memcpy(b, "TOC\x01", 4);
        w32(b + 4, 1), w64(b + 8, 1), w64(b + 16, 2), w64(b + 24, DIRS_AT + 0x18 + 0x50 + 4), w64(b + 32, 2);
        check("two files in a table that holds one are refused", nx2_nup_layout(b, one, 1, &l), -1);
        free(b);
    }

    // a table that holds two folders and says three, the third lying where a file's rows are: refused for the count of folders
    // it claims, and a table that counted a folder's row as 0x10 bytes would have it, and read the file as folders
    {
        const uint64_t two = DIRS_AT + 0x18 * 2 + 0x50 + 4 + 4;  // (two folders, one file, their children, the pool)
        uint8_t *b = calloc(1, two);
        memcpy(b, "TOC\x01", 4);
        w32(b + 4, 1), w64(b + 8, 3), w64(b + 16, 1), w64(b + 24, DIRS_AT + 0x18 * 2 + 0x50 + 4), w64(b + 32, 4);
        check("three folders in a table that holds two are refused", nx2_nup_layout(b, two, 1, &l), -1);
        w64(b + 8, 2);
        check("two folders in a table that holds two are had", nx2_nup_layout(b, two, 1, &l), 0);
        check("their tables are where two folders put them", l.files_at == DIRS_AT + 0x18 * 2 && l.children_at == DIRS_AT + 0x18 * 2 + 0x50, 1);
        free(b);
    }

    // a table of no file at all, that holds two folders and says three: nothing but the size of a folder's row says it can't
    // (a table that counted a folder's row as 0x10 bytes would find room for three, and read the children's rows as folders)
    for (uint64_t folders = 1; folders <= 12; folders++) {
        const uint64_t size = DIRS_AT + 0x18 * 2 + 4 * folders + 8;  // (two folders' rows, a child row for each folder said, the pool)
        uint8_t *b = calloc(1, size);
        memcpy(b, "TOC\x01", 4);
        w32(b + 4, 1), w64(b + 8, folders), w64(b + 16, 0), w64(b + 24, DIRS_AT + 0x18 * 2 + 4 * folders), w64(b + 32, 8);
        const int want = folders <= 2 ? 0 : -1;
        if (nx2_nup_layout(b, size, 1, &l) != want) {
            printf("FAILED: %llu folders in a table that holds two: layout %d\n", (unsigned long long)folders, nx2_nup_layout(b, size, 1, &l)), failed++;
        } else if (!want && (l.files_at != DIRS_AT + 0x18 * folders || l.children_at != DIRS_AT + 0x18 * folders)) {
            printf("FAILED: %llu folders in a table that holds two: a table is not where it was put\n", (unsigned long long)folders), failed++;
        }
        free(b);
    }

    // a table that holds just three folders, and says three: had, for the room is exactly theirs. (A table that counted a
    // folder's row as more than 0x18 bytes would find none for the third.)
    for (uint64_t folders = 1; folders <= 6; folders++) {
        const uint64_t size = DIRS_AT + 0x18 * folders + 4 * folders + 8;  // (their rows, a child row for each, the pool)
        uint8_t *b = calloc(1, size);
        memcpy(b, "TOC\x01", 4);
        w32(b + 4, 1), w64(b + 8, folders), w64(b + 16, 0), w64(b + 24, DIRS_AT + 0x18 * folders + 4 * folders), w64(b + 32, 8);
        if (nx2_nup_layout(b, size, 1, &l)) {
            printf("FAILED: %llu folders in a table of exactly their size: no layout\n", (unsigned long long)folders), failed++;
        } else if (l.files_at != DIRS_AT + 0x18 * folders || l.children_at != l.files_at || l.pool_at != l.children_at + 4 * folders) {
            printf("FAILED: %llu folders in a table of exactly their size: a table is not where it was put\n", (unsigned long long)folders), failed++;
        }
        free(b);
    }

    printf(failed ? "%d check(s) FAILED\n" : "all checks passed\n", failed);
    return failed != 0;
}
