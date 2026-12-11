// arc/data.trpfd merge (see romfs.c trpfd_overlay). The game lists every file of arc/data.trpfs by the FNV-1a 64 hash
// of its RomFS path in lists 0/2 (packed) and 4/5 (loose). A mod that ships a file the game packs needs that hash moved
// from the packed list to the loose one, or the game never looks at the loose file. Two mods with a data.trpfd of
// their own cannot both win (the overlay contest keeps one whole file), so the port builds ONE table from the game's
// own and the paths of every enabled mod. Same rule as tools/trpfd_unlist.py --mode move.
#pragma once
#include <stddef.h>
#include <stdint.h>

// FNV-1a 64 of a RomFS path ('/' separators, no leading slash), the key of the game's file lists.
uint64_t trpfd_hash(const char *path);

// The game's table in[0..n) with every hash of hashes[0..nh) (sorted ascending, no repeats) that lists 0/2 hold taken
// out of them and added to lists 4/5 with its pack info, sorted. *out is malloc'd. Returns 0 on success; else a
// message (the input is not a table this code reads, or the result failed its own check) and *out is NULL.
// *moved: hashes moved; *absent: hashes the game does not list at all (they stay loose-only).
const char *trpfd_merge(const uint8_t *in, size_t n, const uint64_t *hashes, size_t nh, uint8_t **out, size_t *out_n,
                        size_t *moved, size_t *absent);
