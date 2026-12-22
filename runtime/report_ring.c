// See report_ring.h.
#include <string.h>

#include "report_ring.h"

#define RING_BUSY UINT32_MAX   // seq of a slot that a writer owns right now

static RptEvent g_ring[REPORT_RING_N];
static uint32_t g_next;   // the sequence number of the next event (1-based)

void ring_record(uint16_t type, uint16_t tid, uint64_t ts_ns, uint32_t code, uint32_t a0, uint64_t a1) {
    uint32_t n = __atomic_fetch_add(&g_next, 1, __ATOMIC_RELAXED) + 1;   // this event's sequence number
    RptEvent *e = &g_ring[(n - 1) % REPORT_RING_N];
    // Take the slot: a writer preempted here for a whole lap of the ring would otherwise share it with a newer one,
    // and the entry would mix both. The newer event is dropped instead (no waiting: this runs in the crash path).
    if (__atomic_exchange_n(&e->seq, RING_BUSY, __ATOMIC_ACQUIRE) == RING_BUSY) return;
    __atomic_thread_fence(__ATOMIC_RELEASE);   // a reader that sees any new field also sees BUSY
    e->type = type;
    e->tid = tid;
    e->ts_ns = ts_ns;
    e->code = code;
    e->a0 = a0;
    e->a1 = a1;
    __atomic_store_n(&e->seq, n, __ATOMIC_RELEASE);
}

void ring_copy(RptEvent *out) {
    // seqlock per entry: the sequence number must be the same, and non-zero, before and after the copy, else the
    // entry was being written and is left out (seq 0); RING_BUSY is left out too
    for (int i = 0; i < REPORT_RING_N; i++) {
        uint32_t s1 = __atomic_load_n(&g_ring[i].seq, __ATOMIC_ACQUIRE);
        RptEvent tmp = g_ring[i];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&g_ring[i].seq, __ATOMIC_RELAXED);
        out[i] = tmp;
        out[i].seq = (s1 != 0 && s1 != RING_BUSY && s1 == s2) ? s1 : 0;
    }
}

void ring_reset(void) {
    memset(g_ring, 0, sizeof g_ring);
    __atomic_store_n(&g_next, 0, __ATOMIC_RELAXED);
}
