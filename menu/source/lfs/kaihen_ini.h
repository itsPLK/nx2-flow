// SPDX-License-Identifier: GPL-2.0-or-later

// kaiHEN's own config (kaiHEN 20261201, ouncebrew/kaihen PR #43): sdmc:/kaihen/config/kaihen.ini holds a [layeredfs] section
// whose `enabled` key turns LayeredFS on or off. Older kaiHEN had no ini and used the marker file sdmc:/kaihen/layeredfs/disabled
// instead. This reads both, the ini first, the marker as the fall-back for an older kaiHEN. Everything is static and self-contained
// so it can be built and checked on a PC (menu/preview/kaihen_ini_test.cpp), like lfs_core.h.
// The ini is read as kaiHEN itself reads it (hen/source/config.cpp): sections and keys are case-sensitive, a line that starts
// with ';' or '#' is a comment and so is the rest of a line after a ';' that follows a space. Only 1, true, 0 and false
// change the setting.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// (each program uses some of these functions; the test only links a few)
#pragma GCC diagnostic ignored "-Wunused-function"

/// What the config says of LayeredFS.
typedef struct {
    int present;   // a config was read: either the ini (from_ini) or the old marker file
    int enabled;   // LayeredFS is on (the default when nothing says otherwise)
    int from_ini;  // 1: read from sdmc:/kaihen/config/kaihen.ini; 0: fell back to the layeredfs/disabled marker
    char note[120]; // where the answer came from, in words
} KaihenIni;

static int ini_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

// A piece of a line: where it starts and where it ends.
typedef struct {
    const char* at;
    size_t n;
} IniText;

static int ini_equals(IniText t, const char* word) {
    const size_t n = strlen(word);
    return t.n == n && memcmp(t.at, word, n) == 0;
}

// The line without its leading and trailing spaces, and without a comment: a ';' at its start or after a space ends it
// (config.cpp's withoutComment, then trim).
static IniText ini_line(const char* begin, const char* end) {
    size_t n = (size_t)(end - begin);
    for (size_t k = 0; k < n; k++) {
        if (begin[k] == ';' && (k == 0 || ini_space(begin[k - 1]))) {
            n = k;
            break;
        }
    }
    while (n && ini_space(begin[0])) begin++, n--;
    while (n && ini_space(begin[n - 1])) n--;
    return (IniText){begin, n};
}

// kaiHEN's parseBool: 1 and true are on, 0 and false are off. Other values leave the setting unchanged.
static int ini_bool(IniText v, int* out) {
    if (ini_equals(v, "1") || ini_equals(v, "true")) {
        *out = 1;
        return 1;
    }
    if (ini_equals(v, "0") || ini_equals(v, "false")) {
        *out = 0;
        return 1;
    }
    return 0;
}

// Parse one file as the ini. Sets `enabled` and `note`. Returns 1 when a [layeredfs] section with an `enabled` key that has a
// value kaiHEN reads was found, 0 when the file was read and has no such key (LayeredFS then stays on, kaiHEN's default), -1
// when the file couldn't be read. The last valid assignment in [layeredfs] wins, even across repeated sections.
static int kaihen_ini_parse(const char* path, int* enabled, char* note, size_t n) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    // Match kaiHEN's 16 KiB read limit without splitting individual lines.
    char* buffer = (char*)malloc(0x4000);
    if (!buffer) {
        fclose(f);
        return -1;
    }
    const size_t size = fread(buffer, 1, 0x4000, f);
    const int failed = ferror(f);
    fclose(f);
    if (failed) {
        free(buffer);
        return -1;
    }
    int in_section = 0, found_section = 0, got_key = 0;
    const char* const end = buffer + size;
    for (const char* line = buffer; line < end;) {
        const char* newline = (const char*)memchr(line, '\n', (size_t)(end - line));
        const IniText text = ini_line(line, newline ? newline : end);
        line = newline ? newline + 1 : end;
        if (!text.n || text.at[0] == '#') continue;
        if (text.at[0] == '[') {
            // kaiHEN ignores a malformed header and keeps the current section.
            if (text.at[text.n - 1] == ']') {
                const char* name = text.at + 1;
                const char* name_end = text.at + text.n - 1;
                while (name < name_end && ini_space(*name)) name++;
                while (name_end > name && ini_space(name_end[-1])) name_end--;
                const IniText section = {name, (size_t)(name_end - name)};
                in_section = ini_equals(section, "layeredfs");
                if (in_section) found_section = 1;
            }
            continue;
        }
        if (!in_section) continue;
        const char* eq = (const char*)memchr(text.at, '=', text.n);
        if (!eq) continue;  // (no '=': a malformed line, not a key)
        const char* key = text.at;
        const char* key_end = eq;
        const char* val = eq + 1;
        const char* val_end = text.at + text.n;
        while (key < key_end && ini_space(*key)) key++;
        while (key_end > key && ini_space(key_end[-1])) key_end--;
        while (val < val_end && ini_space(*val)) val++;
        while (val_end > val && ini_space(val_end[-1])) val_end--;
        if (!ini_equals((IniText){key, (size_t)(key_end - key)}, "enabled")) continue;
        if (ini_bool((IniText){val, (size_t)(val_end - val)}, enabled)) got_key = 1;
    }
    free(buffer);
    if (!got_key) {
        snprintf(note, n, found_section ? "kaihen.ini's [layeredfs] section has no enabled key that says otherwise: LayeredFS is on"
                                        : "kaihen.ini has no [layeredfs] enabled key: LayeredFS is on");
        return 0;
    }
    snprintf(note, n, *enabled ? "[layeredfs] enabled in kaihen.ini: LayeredFS is on"
                               : "[layeredfs] enabled = 0 in kaihen.ini: LayeredFS is off");
    return 1;
}

// Read what kaiHEN's config says of LayeredFS. The ini first (kaiHEN 20261201 and later); the old marker file
// sdmc:/kaihen/layeredfs/disabled as the fall-back for an earlier kaiHEN (absent: LayeredFS is on).
static void kaihen_ini_read_at(KaihenIni* o, const char* ini_path, const char* disabled_path) {
    memset(o, 0, sizeof *o);
    int enabled = 1;
    const int r = kaihen_ini_parse(ini_path, &enabled, o->note, sizeof o->note);
    if (r >= 0) {
        o->present = 1;
        o->from_ini = 1;
        o->enabled = r ? enabled : 1;  // no key that says otherwise: still on
        return;
    }
    FILE* m = fopen(disabled_path, "r");
    o->present = m ? 1 : 0;
    if (m) fclose(m);
    o->enabled = o->present ? 0 : 1;
    o->from_ini = 0;
    snprintf(o->note, sizeof o->note, o->present ? "sdmc:/kaihen/layeredfs/disabled is there: LayeredFS is off"
                                                 : "no config: LayeredFS is on");
}

// The console's paths (lfs_run.c uses the same sdmc:/ form).
static void kaihen_ini_read(KaihenIni* o) {
    kaihen_ini_read_at(o, "sdmc:/kaihen/config/kaihen.ini", "sdmc:/kaihen/layeredfs/disabled");
}
