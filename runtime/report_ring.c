// See report_ring.h.
#include <string.h>

#include "report_ring.h"

static ReportEvent g_ring[REPORT_RING_N];
static uint32_t g_next;   // the sequence number of the next event (1-based)

void ring_record(uint16_t type, uint16_t tid, uint64_t ts_ns, uint32_t code, uint32_t a0, uint64_t a1) {
    uint32_t n = __atomic_fetch_add(&g_next, 1, __ATOMIC_RELAXED) + 1;   // this event's sequence number
    ReportEvent *e = &g_ring[(n - 1) % REPORT_RING_N];
    __atomic_store_n(&e->seq, 0, __ATOMIC_RELAXED);   // being written: a reader skips it
    e->type = type;
    e->tid = tid;
    e->ts_ns = ts_ns;
    e->code = code;
    e->a0 = a0;
    e->a1 = a1;
    __atomic_store_n(&e->seq, n, __ATOMIC_RELEASE);
}

void ring_copy(ReportEvent *out) {
    // seqlock per entry: the sequence number must be the same, and non-zero, before and after the copy, else the
    // entry was being written and is left out (seq 0)
    for (int i = 0; i < REPORT_RING_N; i++) {
        uint32_t s1 = __atomic_load_n(&g_ring[i].seq, __ATOMIC_ACQUIRE);
        ReportEvent tmp = g_ring[i];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&g_ring[i].seq, __ATOMIC_RELAXED);
        out[i] = tmp;
        out[i].seq = (s1 != 0 && s1 == s2) ? s1 : 0;
    }
}

void ring_reset(void) {
    memset(g_ring, 0, sizeof g_ring);
    __atomic_store_n(&g_next, 0, __ATOMIC_RELAXED);
}
