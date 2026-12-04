// SPDX-License-Identifier: GPL-2.0-or-later

// Host unit tests for ClassifyKind (menu/source/kind.h): what a game is, from whether its main.npdm's ACI0 id is native (04) or
// not, with the code's first word as the fall-back when the id couldn't be read. The FC 27 case (#63): a Switch 1 game compressed
// with ZBIC reads by its first word as a Switch 2 game's, but its program id stays a 0100, so it is a compatibility-mode game.

#include <cstdio>
#include <string>

#include "kind.h"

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

}  // namespace

int main() {
    // A 32-bit game is kind 4 regardless of anything else.
    Check(ClassifyKind(true, 1, 0x0100000000000000ull, 0x0100000000000000ull) == 4, "32-bit: kind 4");

    // A native title (04 id): always native, whatever the program says.
    Check(ClassifyKind(false, 0, 0x04008a90274ec000ull, 0x04008a90274ec000ull) == 2, "native 04 title: kind 2");

    // Enhanced edition: a 0100 title running a native 0400 program.
    Check(ClassifyKind(false, 1, 0x0100f2c0115b6000ull, 0x0400f2c0115b6001ull) == 3, "0100 with native 0400 program: enhanced");

    // #63, EA SPORTS FC 27: a 0100 base + 0100 update, its main NSO compressed ZBIC (first word decompresses to 1), but no native
    // 0400 program. Must stay a compatibility-mode game (kind 1), not enhanced.
    Check(ClassifyKind(false, 1, 0x0100c49025d3e000ull, 0x0100c49025d3e000ull) == 1, "FC 27 (ZBIC, 0100 program): compat, not enhanced");

    // A plain Switch 1 game: 0100 id, first word an instruction (not 1), no native program -> compat.
    Check(ClassifyKind(false, 0x140040ff, 0x0100620012d6e000ull, 0x0100620012d6e000ull) == 1, "plain SW1: compat");

    // First-word fall-back: a 0100 title whose npdm id couldn't be read (0) and whose first word is 1 -> treated enhanced.
    Check(ClassifyKind(false, 1, 0x0100000000010000ull, 0ull) == 3, "unknown program id + first word 1: enhanced fall-back");

    // First-word fall-back: a 0100 title, npdm id unknown, first word an instruction -> compat.
    Check(ClassifyKind(false, 0x140040ff, 0x0100000000010000ull, 0ull) == 1, "unknown program id + instruction: compat");

    // A real enhanced edition with an unreadable npdm (id 0): its first word is 1 (a Switch 2 module), the fall-back keeps it 3.
    Check(ClassifyKind(false, 1, 0x0100f2c0115b6000ull, 0ull) == 3, "enhanced with unreadable npdm + first word 1: still enhanced");

    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}
