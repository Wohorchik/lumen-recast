// arc/data.trpfd merge (see romfs.c trpfd_overlay). The game lists every file of arc/data.trpfs by the FNV-1a 64 hash
// of its RomFS path (lists 0/2: hashes and their pack infos). A mod that ships a file the game packs needs that hash
// out of the list, or the game never looks at the loose file. Two mods with a data.trpfd of their own cannot both win
// (the overlay contest keeps one whole file), so the port builds ONE table from the game's own and the paths of every
// enabled mod.
//
// The edit is made IN PLACE: lists 0/2 are compacted inside their own space and their counts rewritten; the file keeps
// its size and everything else its place. The game aborts at start (SDK Break at sdk+0x17018c) on a table written
// anew, even with the same content and on moving the hashes to lists 4/5, so neither is done. Same method as
// ru-patcher's trpfd_inplace.
#pragma once
#include <stddef.h>
#include <stdint.h>

// FNV-1a 64 of a RomFS path ('/' separators, no leading slash), the key of the game's file lists.
uint64_t trpfd_hash(const char *path);

// The table in[0..n) with every hash of hashes[0..nh) (sorted ascending, no repeats) removed from lists 0/2. *out is a
// malloc'd copy of n bytes, or NULL when nothing is removed. Returns 0 on success; else a message (the input is not a
// table this code reads) and *out is NULL. *removed: hashes taken out; *absent: hashes the list does not hold (their
// files are loose-only anyway).
const char *trpfd_merge(const uint8_t *in, size_t n, const uint64_t *hashes, size_t nh, uint8_t **out, size_t *removed,
                        size_t *absent);
