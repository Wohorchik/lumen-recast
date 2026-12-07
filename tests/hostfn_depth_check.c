// Exercise the host-call wrapper when a fiber resumes on another guest thread.
// The runner inserts the production wrapper here without a test-only API.
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
// INSERT_WRAPPER

typedef struct { int preempt, depth; } ProbeThread;
static ProbeThread original, resumed;
static int left_calls, bad_left;

void kern_host_left(void *t) {
    left_calls++;
    if (t != &resumed) bad_left++;
}

static void same_thread(Cpu *c) {
    if (*kern_host_depth(c->thread) != 1) abort();
}

static void nested(Cpu *c) {
    if (*kern_host_depth(c->thread) != 3) abort();
}

static void migrated(Cpu *c) {
    if (*kern_host_depth(c->thread) != 1) abort();
    // fiber_switch_to restores the saved host depth on the thread that now
    // owns the fiber. The original thread has since resumed its base context.
    original.depth = 0;
    resumed.depth = 1;
    c->thread = &resumed;
}

int main(void) {
    Cpu c = {0};
    c.thread = &original;
    hostfn_tracked(&c, same_thread);
    if (original.depth != 0) return 1;
    original.depth = 2;
    hostfn_tracked(&c, nested);
    if (original.depth != 2) return 2;
    original.depth = 0;
    resumed.preempt = 1;
    hostfn_tracked(&c, migrated);
    printf("migration: original depth %d, resumed depth %d, notifications %d, wrong thread %d\n",
           original.depth, resumed.depth, left_calls, bad_left);
    return original.depth != 0 || resumed.depth != 0 || left_calls != 1 || bad_left;
}
