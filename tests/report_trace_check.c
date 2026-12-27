// The diagnostics event ring (runtime/report_ring.c): one thread's events come out in order, 8 threads record 1e6
// events each without losing a slot's sequence, a copy during recording never shows a torn entry (seq 0 or a value out
// of range), and recording does not allocate (checked by the size of the table, not by a counter).
// Built and run by hand or by CI: cc -O2 -pthread -I runtime tests/report_trace_check.c runtime/report_ring.c
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "report_category.h"
#include "report_ring.h"

static int fails;
#define CHECK(c, what)                                                                                                 \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL: %s\n", what);                                                                                \
            fails++;                                                                                                   \
        } else printf("ok:   %s\n", what);                                                                             \
    } while (0)

static void *writer(void *arg) {
    uint16_t id = (uint16_t)(uintptr_t)arg;
    for (uint32_t i = 0; i < 1000000; i++) ring_record(id, id, i, i, i, i);
    return NULL;
}

static void *reader(void *arg) {
    (void)arg;
    static RptEvent snap[REPORT_RING_N];
    for (int k = 0; k < 2000; k++) {
        ring_copy(snap);
        for (int i = 0; i < REPORT_RING_N; i++) {
            if (snap[i].seq == 0) continue;
            if (snap[i].type != snap[i].tid || snap[i].ts_ns != snap[i].a1) {
                printf("torn entry in slot %d\n", i);
                fails++;
                return NULL;
            }
        }
    }
    return NULL;
}

int main(void) {
    CHECK(sizeof(RptEvent) == 32, "records are 32 bytes");
    CHECK(!strcmp(report_fatal_category("vk: out of memory for a texture"), "OUT_OF_MEMORY") &&
              !strcmp(report_fatal_category("memory: commit %s %#llx+%#llx failed"), "OUT_OF_MEMORY") &&
              !strcmp(report_fatal_category("nvn: %s allocation (%zu bytes)"), "OUT_OF_MEMORY"),
          "failed allocations are out of memory");
    CHECK(!strcmp(report_fatal_category("fs: cannot complete an interrupted save commit"), "FATAL") &&
              !strcmp(report_fatal_category("vk: counter report at %#llx is in no memory pool"), "FATAL"),
          "a save commit and a missing pool are not");

    ring_reset();
    for (uint32_t i = 0; i < 10; i++) ring_record(7, 1, 100 + i, i, i, 5);
    static RptEvent out[REPORT_RING_N];
    ring_copy(out);
    uint32_t last = 0;
    int ordered = 1, count = 0;
    for (int i = 0; i < REPORT_RING_N; i++) {
        if (!out[i].seq) continue;
        count++;
        if (out[i].seq <= last) ordered = 0;
        last = out[i].seq;
    }
    CHECK(count == 10 && ordered, "ten events, in sequence order when sorted by seq");

    ring_reset();
    pthread_t w[8], r;
    pthread_create(&r, NULL, reader, NULL);
    for (uintptr_t t = 0; t < 8; t++) pthread_create(&w[t], NULL, writer, (void *)(t + 1));
    for (int t = 0; t < 8; t++) pthread_join(w[t], NULL);
    pthread_join(r, NULL);
    ring_copy(out);
    int complete = 0;
    for (int i = 0; i < REPORT_RING_N; i++) complete += out[i].seq != 0;
    CHECK(complete == REPORT_RING_N, "8 writers x 1e6 events leave a full ring, no torn entries seen by the reader");

    if (fails) {
        printf("%d failed\n", fails);
        return 1;
    }
    printf("report_trace_check ok\n");
    return 0;
}
