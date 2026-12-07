// Auto output resolution for the Lumen Recast launcher.
// Pure function: no Windows calls, so it builds and tests on any platform.
// Caller passes the primary monitor size in PHYSICAL pixels (process must be DPI-aware).
#pragma once

struct Size {
    int w;
    int h;
    bool operator==(const Size &o) const { return w == o.w && h == o.h; }
};

// screen_w/screen_h: primary monitor, physical pixels.
// nintendo_prompts: true when the player uses Nintendo prompts (or the setting is unset). The game's own rule
// (cfg.c screen_default) keeps 1920x1080 for non-16:9 screens when Xbox prompts are chosen, so we do the same.
// max_height: the "Авто до 1440p" default is 1440. Pass 2160 to allow 4K.
Size auto_output_res(int screen_w, int screen_h, bool nintendo_prompts, int max_height = 1440);
