// The table of contents of a NUP file, held to the size it says it has before anything is read through it.
//
// A NUP v1 table of contents (as the menu's nup_health.cpp and extract.cpp read it; docs/nup-lz4b.md says the one codec's part
// of it) is:
//   +0x00 "TOC\1"  +0x04 u32 packages  +0x08 u64 folders  +0x10 u64 files  +0x18 u64 pool_at  +0x20 u64 pool_size
//   +0x30  packages, 0x40 each
//   then   folders,  0x18 each: name offset, name length, first child, child count
//   then   files,    0x50 each: name offset, name length, size, at, kept, sha256, codec at +0x40
//   then   children, u32 each:  a folder's number, or a file's number + the folders' count
//   then   the pool of names
//
// Every count and place in that header is a 64-bit number taken from the file. Added up as they are, they wrap: 0x18 * 2^61 is 0,
// so a table that says 2^61 folders passes a check of the sums alone, and what is then taken for the folders' place is anywhere.
// Each is held against what is left of toc_size instead, one after the other, and nothing is a place in memory until it has
// passed. The entries are then looked over once, for the same reason: a child number, a name or a child range is a place too.
#pragma once

#include <stdint.h>

typedef struct {
    uint64_t dirs_at, files_at, children_at, pool_at, pool_size, ndirs, nfiles;
} Nx2NupLayout;

static inline uint32_t nx2_nup_r32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint64_t nx2_nup_r64(const uint8_t *p) {
    return (uint64_t)nx2_nup_r32(p) | (uint64_t)nx2_nup_r32(p + 4) << 32;
}

// Where the tables are, when the header's counts are each held within toc_size: 0, and *l is filled; -1 when one is not.
// (The header's own numbers are always put in *l, so that what was refused can be said.)
static inline int nx2_nup_layout(const uint8_t *toc, uint64_t toc_size, uint32_t packages, Nx2NupLayout *l) {
    l->ndirs = nx2_nup_r64(toc + 8), l->nfiles = nx2_nup_r64(toc + 16);
    l->pool_at = nx2_nup_r64(toc + 24), l->pool_size = nx2_nup_r64(toc + 32);
    l->dirs_at = l->files_at = l->children_at = 0;
    // (as the menu's readers of a NUP have it: no package, or more than 64)
    const uint64_t dirs_at = 0x30 + 0x40ull * packages;
    if (!packages || packages > 64 || dirs_at > toc_size) return -1;
    if (l->ndirs > (toc_size - dirs_at) / 0x18) return -1;
    const uint64_t files_at = dirs_at + 0x18ull * l->ndirs;
    if (l->nfiles > (toc_size - files_at) / 0x50) return -1;
    const uint64_t children_at = files_at + 0x50ull * l->nfiles;  // (within toc_size: what is left of it is what nfiles was held to)
    if (l->pool_at > toc_size || l->pool_size > toc_size - l->pool_at) return -1;
    l->dirs_at = dirs_at, l->files_at = files_at, l->children_at = children_at;
    return 0;
}

// Every folder's and every file's own numbers, once: a name inside the pool, a folder's children inside the children table and
// among the nodes there are. 0: they hold.
// (What the folders claim of the children table is counted as it is looked over, and held to what the table can hold, so that
//  this look is over in the time the table takes: each folder alone may claim all of it. Folders that claim the same rows, more
//  of them together than the table has, are refused; what writes a NUP file gives each folder its own rows. This holds this
//  look only: the walk of the folders that follows, in game.c, goes by the folders a folder lists, not by the rows they are at.)
static inline int nx2_nup_entries_ok(const uint8_t *toc, uint64_t toc_size, const Nx2NupLayout *l) {
    const uint64_t nodes = l->ndirs + l->nfiles, room = (toc_size - l->children_at) / 4;
    uint64_t claimed = 0;
    for (uint64_t k = 0; k < l->ndirs; k++) {
        const uint8_t *d = toc + l->dirs_at + 0x18 * k;
        const uint64_t name = nx2_nup_r32(d), len = nx2_nup_r32(d + 4), first = nx2_nup_r32(d + 8), count = nx2_nup_r32(d + 12);
        if (name > l->pool_size || len > l->pool_size - name) return -1;
        if (first > room || count > room - first) return -1;
        claimed += count;
        if (claimed > room) return -1;
        for (uint64_t i = 0; i < count; i++)
            if (nx2_nup_r32(toc + l->children_at + 4 * (first + i)) >= nodes) return -1;
    }
    for (uint64_t k = 0; k < l->nfiles; k++) {
        const uint8_t *f = toc + l->files_at + 0x50 * k;
        const uint64_t name = nx2_nup_r32(f), len = nx2_nup_r32(f + 4);
        if (name > l->pool_size || len > l->pool_size - name) return -1;
    }
    return 0;
}
