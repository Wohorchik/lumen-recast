// png_write.c
#pragma once
#include <stdint.h>

// rgba (w x h, 4 bytes a pixel, alpha dropped) as an RGB PNG at path. 1 on success; 0 when out of memory or the file
// could not be written whole. Any thread.
int png_write_rgb(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);
