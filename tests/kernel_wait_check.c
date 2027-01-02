// runtime/kernel.c alone, on host threads that drive the SVCs, without a game: waits and virtual cores whose order is
// fixed by the core gate, so the outcome does not depend on the host scheduler.
//   clang -O1 -g -pthread -I runtime tests/kernel_wait_check.c -o kernel_wait_check && ./kernel_wait_check
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <time.h>

#include "../runtime/kernel.c"

// ---- the runtime around the kernel, as far as these paths use it
uint32_t rt_trace;
void rt_fatal(const char *f, ...) {
    va_list a;
    va_start(a, f);
    vfprintf(stderr, f, a);
    va_end(a);
    fputc('\n', stderr);
    exit(2);
}
static void keep(const char *f, va_list a);
void rt_log(const char *f, ...) {
    va_list a;
    va_start(a, f);
    keep(f, a);
    va_end(a);
    rt_logf("\n");
}
void rt_logf(const char *f, ...) {
    va_list a;
    va_start(a, f);
    keep(f, a);
    va_end(a);
}
int rt_knob(const char *name, const char *def) { (void)name; return atoi(def); }
int cfg_bool(const char *name) { (void)name; return 0; }
const char *cfg_value(const char *name) { (void)name; return "0"; }
const char *cfg_get(const char *name) { (void)name; return NULL; }
uint64_t plat_now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
// PlatMutex and PlatCond are one zero-initialised pointer: the pthread object is made at first use.
static pthread_mutex_t *mx(PlatMutex *m) {
    void *p = __atomic_load_n(&m->p, __ATOMIC_ACQUIRE);
    if (!p) {
        pthread_mutex_t *n = malloc(sizeof *n);
        pthread_mutex_init(n, NULL);
        if (__atomic_compare_exchange_n(&m->p, &p, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return n;
        free(n);
    }
    return p;
}
static pthread_cond_t *cn(PlatCond *c) {
    void *p = __atomic_load_n(&c->p, __ATOMIC_ACQUIRE);
    if (!p) {
        pthread_cond_t *n = malloc(sizeof *n);
        pthread_cond_init(n, NULL);
        if (__atomic_compare_exchange_n(&c->p, &p, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return n;
        free(n);
    }
    return p;
}
void plat_mutex_lock(PlatMutex *m) { pthread_mutex_lock(mx(m)); }
void plat_mutex_unlock(PlatMutex *m) { pthread_mutex_unlock(mx(m)); }
void plat_cond_init(PlatCond *c) { c->p = NULL; }
void plat_cond_signal(PlatCond *c) { pthread_cond_broadcast(cn(c)); }
void plat_cond_wait(PlatCond *c, PlatMutex *m) { pthread_cond_wait(cn(c), mx(m)); }
int plat_cond_wait_ns(PlatCond *c, PlatMutex *m, uint64_t ns) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += (time_t)(ns / 1000000000);
    t.tv_nsec += (long)(ns % 1000000000);
    if (t.tv_nsec >= 1000000000) t.tv_sec++, t.tv_nsec -= 1000000000;
    return !pthread_cond_timedwait(cn(c), mx(m), &t);
}
void *plat_aligned_alloc(size_t n, size_t align) { return aligned_alloc(align, (n + align - 1) / align * align); }
void *mem_kernel_alloc(uint64_t size, uint64_t align) {
    void *p = plat_aligned_alloc(size, align < 16 ? 16 : align);
    memset(p, 0, size);
    return p;
}

// Guest memory, fibers, the loader and the reports are not reached: abort if they are.
void rt_log_hold(char *buf, size_t n) { (void)buf; (void)n; }
void rt_log_release(void) {}
int plat_mutex_trylock(PlatMutex *m) { return !pthread_mutex_trylock(mx(m)); }
void plat_mutex_lock_shared(PlatMutex *m) { plat_mutex_lock(m); }
void plat_mutex_unlock_shared(PlatMutex *m) { plat_mutex_unlock(m); }
void plat_yield(void) { sched_yield(); }
void plat_sleep_ms(uint32_t ms) { struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000}; nanosleep(&t, NULL); }
void plat_wait_ns(uint64_t ns) { plat_sleep_ms((uint32_t)(ns / 1000000)); }
int plat_thread_spawn(PlatThreadFn fn, void *arg, const char *name, size_t stack) {
    (void)fn; (void)arg; (void)name; (void)stack;
    return 1;
}
#define UNUSED(name, ...) name(__VA_ARGS__) { rt_fatal("kernel_wait_check: %s reached", __func__); }
UNUSED(PlatFiber *plat_fiber_self, void)
UNUSED(void mem_kernel_free, void *p, uint64_t size)
UNUSED(void rt_sj_forget, const Cpu *c)
UNUSED(void plat_aligned_free, void *p)
UNUSED(uint64_t rt_call, Cpu *c, uint64_t fn, int argc, ...)
UNUSED(PlatThread *plat_thread_new_ex, PlatThreadFn fn, void *arg, const char *name, size_t stack)
UNUSED(void plat_thread_join, PlatThread *t)
UNUSED(PlatFiber *plat_fiber_new, size_t stack, void (*fn)(void *), void *arg)
UNUSED(void plat_fiber_switch, PlatFiber *to)
UNUSED(void plat_fiber_free, PlatFiber *f)
const char *ldr_describe(uint64_t a, char *buf, int n) { snprintf(buf, (size_t)n, "%#llx", (unsigned long long)a); return buf; }
UNUSED(uint64_t ldr_symbol, const char *name)
int mem_guest_readable(uint64_t a, uint64_t n) { (void)a; (void)n; return 1; }
void kern_backtrace(const Cpu *c) { (void)c; }
uintptr_t plat_exe_base(void) { return 0; }
UNUSED(uint32_t plat_thread_id, void)
UNUSED(uint64_t plat_thread_cpu_ns, uint32_t tid)
UNUSED(int plat_mem_commit, uint64_t addr, size_t n)
UNUSED(const RtGuestLayout *mem_layout, void)
UNUSED(void perf_main_thread, void)
UNUSED(void ipc_handle_closed, int kind, void *obj)
UNUSED(void report_hang, uint64_t ms)
UNUSED(void report_resume, void)

void plat_thread_stacks(PlatStackFn fn, void *arg) { (void)fn; (void)arg; }
void plat_lock_dump(PlatLogFn line) { (void)line; }
int plat_module_of(uintptr_t addr, char *name, size_t cap, uintptr_t *base) {
    (void)addr; (void)name; (void)cap; (void)base;
    return 0;
}

// every log line also lands here, for the checks of the hang report
static char logged[1 << 16];
static size_t logged_n;

static void keep(const char *f, va_list a) {
    char line[1024];
    vsnprintf(line, sizeof line, f, a);
    fputs(line, stdout);
    size_t n = strlen(line);
    if (logged_n + n < sizeof logged) {
        memcpy(logged + logged_n, line, n);
        logged_n += n;
    }
}

// ---- guest threads on host threads
static int failures;
#define CHECK(cond, what) do { if (!(cond)) failures++; printf("%s: %s\n", (cond) ? "ok" : "FAIL", what); } while (0)

typedef struct { RtThread *t; void (*fn)(RtThread *); pthread_t host; } Guest;

static void *guest_host(void *p) {
    Guest *g = p;
    tcur = g->t;
    lock();
    core_take(tcur);
    unlock();
    g->fn(tcur);
    lock();
    core_put(tcur);
    tcur->exited = 1;
    wake_sync_waiters();
    unlock();
    return NULL;
}
static void make(Guest *g, int prio, uint64_t mask, void (*fn)(RtThread *)) {
    g->t = thr_new(prio, __builtin_ctzll(mask), mask);
    g->fn = fn;
    g->t->started = 1;
    lock();
    thr_link(g->t);
    unlock();
}
static void run(Guest *g) { pthread_create(&g->host, NULL, guest_host, g); }
static void join(Guest *g) { pthread_join(g->host, NULL); }

static uint64_t svc(uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *x1) {
    Cpu c = {0};
    c.x[0] = a0, c.x[1] = a1, c.x[2] = a2, c.x[3] = a3;
    kern_svc(&c, imm);
    if (x1) *x1 = c.x[1];
    return c.x[0];
}
static void until(volatile int *flag) {
    while (!*flag) sched_yield();
}
static int in_state(RtThread *t, int kind) {
    lock();
    int r = t->wkind == kind;
    unlock();
    return r;
}
static int core_waiting(RtThread *t) {
    lock();
    int r = 0;
    for (RtThread *w = g_core_wait; w; w = w->cnext) r |= w == t;
    unlock();
    return r;
}

// ---- an event set and cleared before the woken thread runs again
static uint32_t ev_w[2], ev_r[2], wait_result;
static uint64_t wait_index;
static int64_t wait_ns;

static void waiter(RtThread *t) {
    (void)t;
    wait_result = (uint32_t)svc(0x18, 0, (uint64_t)(uintptr_t)ev_r, 2, (uint64_t)wait_ns, &wait_index);
}
static void set_clear(RtThread *t) {   // holds core 0 from before the signal until after the clear
    (void)t;
    svc(0x11, ev_w[1], 0, 0, 0, NULL);
    svc(0x12, ev_w[1], 0, 0, 0, NULL);
}

static void check_set_clear(void) {
    for (int i = 0; i < 2; i++) {
        Cpu c = {0};
        kern_svc(&c, 0x45);
        ev_w[i] = (uint32_t)c.x[1], ev_r[i] = (uint32_t)c.x[2];
    }
    Guest w, s;
    wait_ns = 500000000;
    make(&w, 44, 1, waiter);
    make(&s, 44, 1, set_clear);
    run(&w);
    while (!in_state(w.t, W_SYNC)) sched_yield();
    run(&s);
    join(&s);
    join(&w);
    CHECK(wait_result == 0 && wait_index == 1, "SignalEvent then ClearEvent ends a wait with that event's index");
    wait_ns = 20000000;
    make(&w, 44, 1, waiter);
    run(&w);
    join(&w);
    CHECK(wait_result == R_TIMEOUT, "a wait on cleared events times out");
}

static void *watchdog(void *arg) {
    plat_sleep_ms(20000);
    puts("FAIL: a thread never came back");
    exit(1);
    return arg;
}

// ---- a thread that waits for a virtual core, changed by another one
static volatile int release, ran;
static void holder(RtThread *t) {   // no SVC: keeps core 0 until released
    (void)t;
    until(&release);
}
static void runs(RtThread *t) {
    (void)t;
    ran = 1;
}

static void check_core_waiter(void) {
    Guest h, w;
    release = ran = 0;
    make(&h, 50, 1, holder);
    make(&w, 55, 1, runs);
    run(&h);
    while (h.t->cur_core != 0) sched_yield();
    run(&w);
    while (!core_waiting(w.t)) sched_yield();
    svc(0x0D, w.t->handle, 40, 0, 0, NULL);
    CHECK(__atomic_load_n(&h.t->preempt, __ATOMIC_ACQUIRE), "raising a waiter's priority asks the holder for its core");
    svc(0x0F, w.t->handle, 1, 3, 0, NULL);
    for (int i = 0; i < 1000 && !ran; i++) plat_sleep_ms(1);
    CHECK(ran, "a waiter whose new core mask names a free core runs on it");
    release = 1;
    join(&h);
    join(&w);
}

// ---- the report a stall or a window close writes
static void sleeper(RtThread *t) {
    (void)t;
    wait_result = (uint32_t)svc(0x18, 0, (uint64_t)(uintptr_t)ev_r, 2, (uint64_t)-1, &wait_index);
}

static void check_report(void) {
    Guest w, h;
    release = 0;
    make(&w, 44, 1, sleeper);
    run(&w);
    while (!in_state(w.t, W_SYNC)) sched_yield();
    make(&h, 44, 2, holder);
    run(&h);
    while (h.t->cur_core != 1) sched_yield();
    logged_n = 0;
    kern_exit_snapshot();
    logged[logged_n] = 0;
    CHECK(strstr(logged, "sync for ") && strstr(logged, "event, not signalled") && strstr(logged, "running on core 1"),
          "the snapshot names each thread's state and the events it waits for");
    release = 1;
    svc(0x11, ev_w[0], 0, 0, 0, NULL);
    join(&w);
    join(&h);
}

int main(void) {
    pthread_t dog;
    pthread_create(&dog, NULL, watchdog, NULL);
    setvbuf(stdout, NULL, _IONBF, 0);
    check_set_clear();
    check_core_waiter();
    check_report();
    printf("%d failure(s)\n", failures);
    return failures != 0;
}
