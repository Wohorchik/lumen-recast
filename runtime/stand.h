// Frame replay stand (probe). TOTK_STAND_CAPTURE=<dir> with TOTK_STAND_FRAME=<n> writes <dir>/frame.bin, everything
// the back end reads to draw the n-th presented frame, and <dir>/capture.png, that frame. TOTK_STAND_PLAY=<dir> replays
// the file without running game code and writes <dir>/replay.png. Both unset: nothing here runs.
// The file holds game data: it stays on the machine that made it.
#pragma once
#include <stdint.h>
#include <stdio.h>

#include "gfx.h"
#include "host.h"

// ---- capture hooks (NVN front end, game thread)
void nvn_stand_submit(const uint64_t *handles, int n);      // before the back end replays a submission
void nvn_stand_present(const tex_t *t, const int crop[4], uint64_t presents);   // after the present was queued
int nvn_stand_play(const char *dir);                        // process exit code
// Before the guest memory is reserved: the capture's stack/heap and alias addresses when TOTK_STAND_PLAY is set.
int nvn_stand_peek(uint64_t *low, uint64_t *alias);
void nvn_stand_submitted(void);                             // after the back end took the submission

// ---- the pieces each layer writes and reads
static inline void stand_w(FILE *f, const void *p, size_t n) {
    if (n && fwrite(p, 1, n, f) != n) rt_fatal("stand: write failed (disk full?)");
}
static inline void stand_r(FILE *f, void *p, size_t n) {
    if (n && fread(p, 1, n, f) != n) rt_fatal("stand: the capture file is truncated");
}
static inline void stand_w32(FILE *f, uint32_t v) { stand_w(f, &v, sizeof v); }
static inline void stand_w64(FILE *f, uint64_t v) { stand_w(f, &v, sizeof v); }
static inline uint32_t stand_r32(FILE *f) { uint32_t v; stand_r(f, &v, sizeof v); return v; }
static inline uint64_t stand_r64(FILE *f) { uint64_t v; stand_r(f, &v, sizeof v); return v; }

// vk_memory.c: pools and the content of device-local pool buffers
void vk_stand_pools_save(FILE *f);
void vk_stand_pools_load(FILE *f);                          // MemoryPoolInitialize and MapVirtual of what differs
// vk_exec.c: what the replay keeps bound from one submission to the next
void vk_stand_exec_save(FILE *f);
void vk_stand_exec_load(FILE *f);
// vk_exec_draw.c: the program that serves the loaded stage bindings (it may be a host object of the replay)
struct VkExec;
void vk_stand_exec_program(struct VkExec *ex);
void vk_stand_devbuf_save(FILE *f);
void vk_stand_devbuf_load(FILE *f);
// vk_texture.c: images whose content is not in pool storage, and the descriptor slots
void vk_stand_images_save(FILE *f);
void vk_stand_images_load(FILE *f);
void vk_stand_slots_save(FILE *f);
void vk_stand_slots_load(FILE *f);                          // registers the slots that differ from the last load
// nvn_api_cmd.c: recording copies and the texture pins they name
const tex_t *nvn_stand_pin(const tex_t *saved);             // the player's one host object for a pinned texture
void nvn_stand_handles_save(FILE *f, const uint64_t *handles, int n);
int nvn_stand_handles_load(FILE *f, uint64_t *handles, int cap);
// nvn_api_core.c
void nvn_stand_state_get(int *depth_minus_w, uint64_t *serial);
void nvn_stand_state_set(int depth_minus_w, uint64_t serial);
