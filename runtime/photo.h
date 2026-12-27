// photo.c: the pictures the game saves (its photo mode).
#pragma once
#include "tex.h"

void photo_request(void);                                // any thread: the next presented picture is a photo
void photo_present(const tex_t *t, const int crop[4]);   // the render thread, after each present
void photo_flush(void);                                  // at exit: waits (up to 5 s) for a photo still being written
