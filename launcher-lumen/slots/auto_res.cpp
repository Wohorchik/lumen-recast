#include "auto_res.hpp"

#include <cmath>

namespace {

// 16:9 sizes, ascending, as run.bat and the game's menu list them.
const Size k16x9[] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}};

// Other shapes: copied from runtime/cfg.c (SHAPED), keep in sync with the game.
const Size kShaped[] = {
    {2560, 1080}, {3440, 1440}, {3840, 1600}, {5120, 2160},  // 21:9
    {3840, 1080}, {5120, 1440},                              // 32:9
    {1280, 800},  {1680, 1050}, {1920, 1200}, {2560, 1600},  // 16:10
    {1920, 1280}, {2160, 1440}, {2256, 1504}, {2880, 1920}, {3000, 2000},  // 3:2
};

const Size kFallback{1920, 1080};

}  // namespace

Size auto_output_res(int sw, int sh, bool nintendo_prompts, int max_height) {
    if (sw <= 0 || sh <= 0) return kFallback;
    const double r = static_cast<double>(sw) / sh;
    const bool is_16x9 = std::fabs(r / (16.0 / 9.0) - 1.0) <= 0.01;

    if (is_16x9) {
        // The largest 16:9 size that fits the screen and the height cap. Exact matches are the largest that fits.
        Size best = kFallback;
        bool found = false;
        for (const Size &s : k16x9) {
            if (s.w <= sw && s.h <= sh && s.h <= max_height) {
                best = s;  // ascending, so the last one that fits is the largest
                found = true;
            }
        }
        return found ? best : kFallback;
    }

    if (!nintendo_prompts) return kFallback;  // game rule: Xbox prompts keep 1920x1080 on other shapes

    // Same rule as cfg.c screen_default(): the smallest entry at least 1080 high that fits, else the largest that fits.
    int best = -1, fit = -1;
    for (int i = 0; i < static_cast<int>(sizeof kShaped / sizeof *kShaped); i++) {
        const Size s = kShaped[i];
        if (std::fabs(static_cast<double>(s.w) / s.h / r - 1.0) > 0.01) continue;
        if (s.w > sw || s.h > sh || s.h > max_height) continue;
        if (fit < 0 || s.w > kShaped[fit].w) fit = i;
        if (s.h >= 1080 && (best < 0 || s.w < kShaped[best].w)) best = i;
    }
    if (best < 0) best = fit;
    if (best >= 0) return kShaped[best];
    // No shaped size fits: keep 1920x1080 on screens that can show it, else the smallest 16:9 size (1280x720).
    return sw >= 1920 && sh >= 1080 ? kFallback : Size{1280, 720};
}
