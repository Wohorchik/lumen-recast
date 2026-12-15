// The diagnostics event ring (report.c): the last 512 rare events, for trace.bin at a crash, a fatal error or a hang.
// Recording takes no lock and no allocation; each entry carries its sequence number, written last, so a reader skips
// an entry that was being written. Pure C, no platform calls: tests/report_trace_check.c builds it alone.
#ifndef REPORT_RING_H
#define REPORT_RING_H
#include <stddef.h>
#include <stdint.h>

#define REPORT_RING_N 512

// 32 bytes, little-endian on disk: seq (1-based, 0 = never written), type, tid, ts_ns, code, a0, a1.
typedef struct {
    uint32_t seq;
    uint16_t type;
    uint16_t tid;
    uint64_t ts_ns;
    uint32_t code;
    uint32_t a0;
    uint64_t a1;
} ReportEvent;

_Static_assert(sizeof(ReportEvent) == 32, "trace.bin records are 32 bytes");

void ring_record(uint16_t type, uint16_t tid, uint64_t ts_ns, uint32_t code, uint32_t a0, uint64_t a1);
// Copies the ring into out (REPORT_RING_N entries) in slot order; the reader sorts by seq.
void ring_copy(ReportEvent *out);
// Test support: forget everything.
void ring_reset(void);

#endif
