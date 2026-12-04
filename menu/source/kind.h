// SPDX-License-Identifier: GPL-2.0-or-later

// What a game is, for its LayeredFS start (menu/source/extract.cpp's WriteInfo picks the kind it shows and the donors it takes).
// Everything is one inline function so it builds and checks on a PC (menu/preview/kind_test.cpp), like kaihen_ini.h.
#pragma once

#include <cstdint>

/// A game's kind (as menu/source/lfs/lfs_donor.h counts them):
///   4 a 32-bit game for the earlier console (its main.npdm's 64-bit flag clear);
///   2 a native game (its program's own id, its main.npdm's ACI0, is a 04 id);
///   3 an enhanced edition (a 0100 title that runs with a native 0400 program);
///   1 a compatibility-mode game (a 0100 title running as itself).
/// The program's own id decides native from compat, NOT the code's first word: a Switch 1 game compressed with ZBIC (firmware
/// 22.0.0+) reads as a Switch 2 game's by that word alone (issue #63, EA SPORTS FC 27: its decompressed first word is also 1).
/// When the program's id can't be read (no META/ACI0 in the npdm), the first word is the fall-back.
inline int ClassifyKind(bool bits32, long long first_word, std::uint64_t title, std::uint64_t npdm_program) {
    if (bits32) {
        return 4;
    }
    if ((title >> 56) == 0x04) {
        return 2;  // a native title (04): always native, whatever its program says
    }
    // an enhanced edition is a 0100 title running a native 0400 program. The program's own id is the sign; the first word only
    // when the id couldn't be read (an older npdm, or one without an ACI0).
    const bool program_native = npdm_program ? ((npdm_program >> 56) == 0x04) : (first_word == 1);
    return program_native ? 3 : 1;
}
