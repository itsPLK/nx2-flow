// SPDX-License-Identifier: GPL-2.0-or-later

// Host unit tests for kaihen_ini_read_at (menu/source/lfs/kaihen_ini.h): reading the [layeredfs] enabled key of
// sdmc:/kaihen/config/kaihen.ini, with the layeredfs/disabled marker file as the fall-back for an older kaiHEN. The paths are
// given when reading so a PC can point them at scratch files instead of the console's real card.

#include <cstdio>
#include <cstring>
#include <string>

#include "lfs/kaihen_ini.h"

namespace {

int g_checked = 0;
int g_failed = 0;

void Check(bool held, const std::string& what) {
    ++g_checked;
    if (!held) {
        ++g_failed;
        std::printf("FAILED: %s\n", what.c_str());
    }
}

bool Write(const char* path, const char* text) {
    FILE* f = fopen(path, "w");
    if (!f) return false;
    fputs(text, f);
    fclose(f);
    return true;
}

bool Remove(const char* path) {
    return remove(path) == 0;
}

KaihenIni Read(const char* ini, const char* disabled) {
    KaihenIni o;
    kaihen_ini_read_at(&o, ini, disabled);
    return o;
}

}  // namespace

int main() {
    const char* ini = "/tmp/kaihen_ini_test.ini";
    const char* dis = "/tmp/kaihen_ini_disabled";

    // No files at all: LayeredFS is on by default, no config.
    Remove(ini);
    Remove(dis);
    {
        KaihenIni o = Read(ini, dis);
        Check(o.present == 0, "no files: not present");
        Check(o.enabled == 1, "no files: enabled");
        Check(o.from_ini == 0, "no files: not from ini");
    }

    // Only the old marker file: off, and read from the marker (not the ini).
    Remove(ini);
    Write(dis, "");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.present == 1, "marker only: present");
        Check(o.enabled == 0, "marker only: off");
        Check(o.from_ini == 0, "marker only: from marker");
    }
    Remove(dis);

    // A modern ini saying enabled = yes.
    Write(ini, "[layeredfs]\nenabled = 1\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.present == 1, "ini yes: present");
        Check(o.enabled == 1, "ini yes: on");
        Check(o.from_ini == 1, "ini yes: from ini");
    }

    // enabled = 0 turns it off.
    Write(ini, "[layeredfs]\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "ini 0: off");
        Check(o.from_ini == 1, "ini 0: from ini");
    }

    // Spaces around the key and the value, and a comment after the value.
    Write(ini, "; a comment line\n[layeredfs]\n  enabled   =  0   ; turned off here\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.present == 1, "spaced off: present");
        Check(o.enabled == 0, "spaced off: off");
    }

    // A different section first, then [layeredfs]: only the right section's key counts.
    Write(ini, "[modules]\nattach = 1\n[layeredfs]\nenabled = false\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "attach under modules ignored, layeredfs false: off");
        Check(o.from_ini == 1, "from ini");
    }

    // The [layeredfs] section present but no enabled key: still on (kaiHEN's default).
    Write(ini, "[layeredfs]\nfoo = bar\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.present == 1, "section no key: present");
        Check(o.enabled == 1, "section no key: still on");
    }

    // An empty value reads as on.
    Write(ini, "[layeredfs]\nenabled =\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "empty value: on");
    }

    // A later [layeredfs] overrides an earlier one (last write wins).
    Write(ini, "[layeredfs]\nenabled = 1\n[other]\nx = 1\n[layeredfs]\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "last section wins: off");
    }

    // kaiHEN's own layout (hen/README.md's example): [layeredfs] first, then the other sections. The key in the
    // section it belongs to is still the answer: a section that follows must not make it look as if it wasn't there.
    Write(ini, "[layeredfs]\nenabled = 0\n[modules]\nattach = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "enabled = 0 followed by [modules]: off");
        Check(o.from_ini == 1, "enabled = 0 followed by [modules]: from ini");
    }

    // The same with a game's own section after it, and with a game section before it.
    Write(ini, "[layeredfs]\nenabled = 0\n[game.0400486024dec000]\nattach = 1\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "enabled = 0 followed by a game section: off");
    }
    Write(ini, "[game.0400486024dec000]\nattach = 1\n[layeredfs]\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "a game section before enabled = 0: off");
    }

    // A key under another section never counts, whatever it is called.
    Write(ini, "[modules]\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "enabled under [modules]: ignored, on");
    }

    // A key that isn't followed by '=' is no key at all (kaiHEN counts the line as malformed and keeps the default).
    Write(ini, "[layeredfs]\nenabled\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "enabled with no value: on");
    }

    // kaiHEN's parser is case-sensitive for sections and keys (config.hpp): [LayeredFS] and Enabled are other names.
    Write(ini, "[LayeredFS]\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "[LayeredFS] is another section: on");
    }
    Write(ini, "[layeredfs]\nEnabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "Enabled is another key: on");
    }

    // kaiHEN reads a value as 1/true or 0/false only: anything else keeps the default (on).
    Write(ini, "[layeredfs]\nenabled = no\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "enabled = no: not a value kaiHEN reads, on");
    }
    Write(ini, "[layeredfs]\nenabled = OFF\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "enabled = OFF: not a value kaiHEN reads, on");
    }
    Write(ini, "[layeredfs]\nenabled = true\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "enabled = true: on");
    }

    // A comment runs from a ';' that follows a space (kaiHEN: config.cpp's withoutComment). Without the space the
    // ';' is part of the value, which then isn't one kaiHEN reads.
    Write(ini, "[layeredfs]\nenabled = 0 ; mods off for now\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "enabled = 0 ; comment: off");
    }
    Write(ini, "[layeredfs]\nenabled=0;off\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "enabled=0;off: the value is 0;off, on");
    }

    // The section's name is what is between the brackets, trimmed: "[ layeredfs ]" is [layeredfs], but
    // "[layeredfs]x" is not a section at all.
    Write(ini, "[ layeredfs ]\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "[ layeredfs ]: off");
    }
    Write(ini, "[layeredfs]x\nenabled = 0\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 1, "[layeredfs]x is a malformed line: on");
    }

    // Only a valid assignment changes the last valid value.
    Write(ini, "[layeredfs]\nenabled = 0\n[layeredfs]\n");
    Check(Read(ini, dis).enabled == 0, "an empty repeated section keeps the earlier value");
    Write(ini, "[layeredfs]\nenabled = 0\nenabled = invalid\n");
    Check(Read(ini, dis).enabled == 0, "an invalid value keeps the earlier value");
    Write(ini, "[layeredfs]\n[malformed\nenabled = 0\n");
    Check(Read(ini, dis).enabled == 0, "a malformed header keeps the current section");
    const std::string spaced = "[layeredfs]\n" + std::string(300, ' ') + "enabled = 0\n";
    Write(ini, spaced.c_str());
    Check(Read(ini, dis).enabled == 0, "a long line is read whole");
    const std::string beyond = std::string(0x4000, '\n') + "[layeredfs]\nenabled = 0\n";
    Write(ini, beyond.c_str());
    Check(Read(ini, dis).enabled == 1, "bytes beyond the reference parser limit are ignored");

    // Windows line ends and no line end at all.
    Write(ini, "[layeredfs]\r\nenabled = 0\r\n[modules]\r\nattach = 0\r\n");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "CRLF lines: off");
    }
    Write(ini, "[layeredfs]\nenabled = 0");
    {
        KaihenIni o = Read(ini, dis);
        Check(o.enabled == 0, "no line end at the end: off");
    }

    Remove(ini);
    Remove(dis);

    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}
