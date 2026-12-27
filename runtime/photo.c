// Photos taken in the game. The game asks the system for a screenshot (nn::album::SaveCurrentScreenshot, ov_offline.c);
// the next presented picture goes to screenshots/photo_<date>.png beside the executable, as the game drew it: its own
// resolution, the part the present shows, without the port's menu or overlay. Following PokeZ-ARecomp 6492727
// (Hexveil404, MIT). The read waits for the GPU once, on the render thread; the PNG is written on a thread of its own.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gfx.h"
#include "host.h"
#include "nvn_api.h"
#include "photo.h"
#include "platform/platform.h"
#include "png_write.h"

typedef struct { uint32_t w, h; uint8_t *px; char path[PLAT_PATH_MAX]; } Photo;

static volatile int32_t requested, writing;

void photo_request(void) { plat_xchg32(&requested, 1); }

static void write_main(void *arg) {
    Photo *p = arg;
    char tmp[PLAT_PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", p->path);
    if (png_write_rgb(tmp, p->px, p->w, p->h) && plat_file_replace(tmp, p->path))
        rt_log("photo: saved %s (%ux%u)", p->path, p->w, p->h);
    else {
        plat_file_delete(tmp);
        rt_log("photo: cannot write %s", p->path);
    }
    free(p->px);
    free(p);
    plat_add32(&writing, -1);
}

// <exe dir>/screenshots/photo_<date>.png, with _2, _3 ... for more in the same second.
static int photo_path(char *out, size_t cap) {
    char dir[PLAT_PATH_MAX];
    char *cut = plat_exe_path(dir, sizeof dir) ? plat_last_sep(dir) : NULL;
    if (cut) *cut = 0;
    else snprintf(dir, sizeof dir, ".");
    char folder[PLAT_PATH_MAX + 16];
    snprintf(folder, sizeof folder, "%s/screenshots", dir);
    plat_file_mkdir_p(folder);
    struct tm tm;
    if (!plat_localtime((int64_t)time(NULL), &tm)) memset(&tm, 0, sizeof tm);
    char day[32];
    strftime(day, sizeof day, "%Y-%m-%d_%H-%M-%S", &tm);
    static char last[32];
    static int nth;   // a second one in this second: the first may not be on the disk yet
    nth = strcmp(day, last) ? 1 : nth + 1;
    snprintf(last, sizeof last, "%s", day);
    for (;; nth++) {
        int n = nth < 2 ? snprintf(out, cap, "%s/photo_%s.png", folder, day)
                        : snprintf(out, cap, "%s/photo_%s_%d.png", folder, day, nth);
        if (n < 0 || (size_t)n >= cap) return 0;
        if (!plat_file_exists(out)) return 1;
        if (nth >= 100) return 0;
    }
}

void photo_present(const tex_t *t, const int crop[4]) {
    if (!requested || !plat_xchg32(&requested, 0)) return;
    int fmt = t->d.format;
    int bgra = fmt == NVN_FORMAT_BGRA8 || fmt == NVN_FORMAT_BGRA8_SRGB;
    if (!bgra && fmt != NVN_FORMAT_RGBA8 && fmt != NVN_FORMAT_RGBA8_SRGB) {
        rt_log("photo: not saved: the presented picture has NVN format %#x", fmt);
        return;
    }
    int w = (int)t->d.width, h = (int)t->d.height, x = 0, y = 0, cw = w, ch = h;
    if (crop && crop[2] > 0 && crop[3] > 0) {   // the part the present shows (gfx_present.c)
        x = crop[0] > 0 ? crop[0] : 0, y = crop[1] > 0 ? crop[1] : 0;
        cw = x + crop[2] > w ? w - x : crop[2];
        ch = y + crop[3] > h ? h - y : crop[3];
    }
    if (cw <= 0 || ch <= 0) return;
    Photo *p = malloc(sizeof *p);
    uint8_t *all = malloc(4ull * (size_t)w * (size_t)h), *px = malloc(4ull * (size_t)cw * (size_t)ch);
    if (!p || !all || !px || !photo_path(p->path, sizeof p->path)) {
        rt_log("photo: not saved: no memory or no file name");
        free(p), free(all), free(px);
        return;
    }
    view_t view;
    memset(&view, 0, sizeof view);
    NVNcopyRegion r = {.width = w, .height = h, .depth = 1};
    if (gfx_replay_async()) gfx_backend()->finish();   // the presented frame may still be queued for the replay
    gfx_backend()->read_texels(t, &view, &r, all, 4ull * (size_t)w, 4ull * (size_t)w * (size_t)h);
    for (int row = 0; row < ch; row++) {
        const uint8_t *s = all + 4ull * ((size_t)(y + row) * (size_t)w + (size_t)x);
        uint8_t *d = px + 4ull * (size_t)row * (size_t)cw;
        for (int i = 0; i < cw; i++, s += 4, d += 4)
            d[0] = s[bgra ? 2 : 0], d[1] = s[1], d[2] = s[bgra ? 0 : 2], d[3] = 255;
    }
    free(all);
    p->w = (uint32_t)cw, p->h = (uint32_t)ch, p->px = px;
    plat_add32(&writing, 1);
    if (!plat_thread_spawn(write_main, p, "photo", 0)) write_main(p);
}

void photo_flush(void) {
    uint64_t t0 = plat_now_ns();
    while (writing && plat_now_ns() - t0 < 5000000000ull) plat_sleep_ms(10);
}
