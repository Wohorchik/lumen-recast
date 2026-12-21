// TOTK_TEST_REPEAT=1 (default off): makes test runs of one build easier to compare (test_repeat.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

int test_repeat_on(void);
int rt_random(void *out, size_t n);   // plat_random, or a seeded stream under TOTK_TEST_REPEAT
void test_repeat_frame(uint64_t frame, uint64_t draws);   // every flushed frame: draws the game issued
uint64_t test_repeat_script_tick(uint64_t frame, uint64_t tick);   // the tick the input script runs on
