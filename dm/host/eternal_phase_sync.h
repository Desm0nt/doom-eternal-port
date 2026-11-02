// DOOM Eternal command-stream completion, included by hle_svc.c only.
// The guest producer waits AFTER Submit. A renderer can observe completion and
// rearm the same guest counter before that wait starts (counter ABA). Track the
// final stream chunk separately; never treat an intermediate job as completion.
#if defined(__linux__) && defined(__aarch64__)
#include <sys/syscall.h>
#include <linux/futex.h>

void *dm_nos_wait_begin(int kind, uint64_t obj, uint64_t lr);
void dm_nos_wait_end(void *tok);

typedef struct {
    uint32_t *counter;
    _Atomic uint32_t completed;
} eternal_phase_t;
static eternal_phase_t g_eternal_phase[2];
static uintptr_t g_eternal_phase_resume __attribute__((used));

static eternal_phase_t *eternal_phase_find(uint32_t *counter) {
    for (unsigned i = 0; i < 2; i++)
        if (g_eternal_phase[i].counter == counter) return &g_eternal_phase[i];
    return NULL;
}

static void eternal_phase_complete(void *manager, uint32_t *counter) {
    eternal_phase_t *phase = eternal_phase_find(counter);
    // Save phase identity before the guest function, which clobbers x0/x1 and
    // may tail-call ReleaseSemaphore. Keep its existing renderer notification.
    void (**vtable)(void *, uint32_t *) = *(void (***)(void *, uint32_t *))manager;
    vtable[0x100 / sizeof(void *)](manager, counter);
    if (phase) {
        atomic_fetch_add_explicit(&phase->completed, 1, memory_order_release);
        syscall(SYS_futex, (uint32_t *)&phase->completed, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
    }
}

static void __attribute__((used, noinline)) eternal_phase_submit_wait(void *manager, uint64_t handle, uint32_t *counter) {
    eternal_phase_t *phase = eternal_phase_find(counter);
    // Capture BEFORE Submit: a complete chain may run before Submit returns.
    uint32_t before = phase ? atomic_load_explicit(&phase->completed, memory_order_acquire) : 0;
    void (**submit)(void *, uint64_t) = *(void (***)(void *, uint64_t))manager;
    submit[0x78 / sizeof(void *)](manager, handle);
    if (!phase) {
        void (**wait)(void *, uint32_t *) = *(void (***)(void *, uint32_t *))manager;
        wait[0xf0 / sizeof(void *)](manager, counter);
        return;
    }
    if (atomic_load_explicit(&phase->completed, memory_order_acquire) != before) return;
    // This producer is single-flight across BOTH phases: it cannot pop another
    // stream until this wait returns. Only the final chunk publishes once, so a
    // 32-bit sequence cannot wrap while one submission is outstanding.
    void *token = dm_nos_wait_begin(7, (uint64_t)(uintptr_t)counter, g_eternal_phase_resume);
    while (atomic_load_explicit(&phase->completed, memory_order_acquire) == before) {
        long r = syscall(SYS_futex, (uint32_t *)&phase->completed, FUTEX_WAIT_PRIVATE, before, NULL, NULL, 0);
        if (r < 0 && errno != EAGAIN && errno != EINTR)
            die("stream completion: futex wait failed errno %d", errno);
    }
    dm_nos_wait_end(token);
}

// Entered by BR in the producer's existing frame, immediately before its old
// Submit call. x1 is the job handle. Its original saved LR is in that frame;
// after the C call resume the loop, never RET using the overwritten caller LR.
// Android reserves real x18; the thunk and C compiler leave it untouched.
static void __attribute__((naked, used)) eternal_phase_submit_thunk(void) {
    __asm__ volatile(
        "mov x0, x23\n"
        "mov x2, x22\n"
        "bl eternal_phase_submit_wait\n"
        "adrp x16, g_eternal_phase_resume\n"
        "ldr x16, [x16, :lo12:g_eternal_phase_resume]\n"
        "br x16\n");
}

static void eternal_phase_completion_patch(module_t *m) {
    const char *e = getenv("DM_STREAM_COMPLETION_FIX");
    if (e && !strcmp(e, "0")) { LOG("[patch] stream completion: disabled"); return; }
    const uint64_t producer = 0x33a7240, terminal = 0x33a7998;
    static const uint32_t producer_original[] = {
        0xf94002e8, 0xf9403d08, 0xaa1703e0, 0xd63f0100, 0xf9462ea0,
        0xf9400008, 0xf9407908, 0xaa1603e1, 0xd63f0100
    };
    static const uint32_t terminal_original[] = {
        0xf9400288, 0xf9400661, 0xf9408102, 0xaa1403e0,
        0xa9564ff4, 0xa95557f6, 0xa9545ff8, 0xa95367fa,
        0xa9526ffc, 0xa9517bfd, 0x9105c3ff, 0xd61f0040
    };
    if (!m->base || m->size < 0x7a02658 || !m->text_end ||
        m->text_end < terminal + sizeof terminal_original ||
        memcmp(m->base + producer, producer_original, sizeof producer_original) ||
        memcmp(m->base + terminal, terminal_original, sizeof terminal_original) ||
        *(uint32_t *)(m->base + 0x33a7994) != 0x14000004) {
        LOG("[patch] stream completion: unexpected main bounds/instructions; neither site patched"); return;
    }
    uint64_t thunk = (uint64_t)(uintptr_t)eternal_phase_submit_thunk;
    uint64_t complete = (uint64_t)(uintptr_t)eternal_phase_complete;
    uint32_t producer_code[] = {
        0x58000050, 0xd61f0200, // ldr x16, +8; br x16
        (uint32_t)thunk, (uint32_t)(thunk >> 32),
        (uint32_t)complete, (uint32_t)(complete >> 32), 0xd503201f
    };
    // Literal is producer+0x10. Leave empty-stream mov/blr at 725c/7260 and
    // the continuation's shared mov x0,x20 at 79a4 completely unchanged.
    int64_t delta = (int64_t)(producer + 0x10) - (int64_t)(terminal + 4);
    uint32_t terminal_code[] = {
        0xf9400661, 0x58000002 | (((uint32_t)(delta / 4) & 0x7ffff) << 5), 0xd503201f
    };
    uintptr_t pg = (uintptr_t)getpagesize(), pages[2];
    if (!pg || (pg & (pg - 1))) return;
    pages[0] = (uintptr_t)(m->base + producer) & ~(pg - 1);
    pages[1] = (uintptr_t)(m->base + terminal) & ~(pg - 1);
    unsigned count = pages[0] == pages[1] ? 1 : 2, opened = 0;
    for (; opened < count; opened++) if (mprotect((void *)pages[opened], pg, PROT_READ | PROT_WRITE)) {
        int saved_errno = errno, restored = 1;
        for (unsigned i = 0; i < opened; i++)
            if (mprotect((void *)pages[i], pg, PROT_READ | PROT_EXEC)) restored = 0;
        if (!restored) die("stream completion: RX rollback failed");
        LOG("[patch] stream completion: RW protection errno %d; neither site patched", saved_errno); return;
    }
    g_eternal_phase[0].counter = (uint32_t *)(m->base + 0x7a02650);
    g_eternal_phase[1].counter = (uint32_t *)(m->base + 0x7a02654);
    g_eternal_phase_resume = (uintptr_t)(m->base + 0x33a7264);
    memcpy(m->base + producer, producer_code, sizeof producer_code);
    memcpy(m->base + terminal, terminal_code, sizeof terminal_code);
    sys_icache_invalidate(m->base + producer, sizeof producer_code);
    sys_icache_invalidate(m->base + terminal, sizeof terminal_code);
    int restored = 1;
    for (unsigned i = 0; i < count; i++)
        if (mprotect((void *)pages[i], pg, PROT_READ | PROT_EXEC)) restored = 0;
    if (!restored) die("stream completion: RX restoration failed");
    LOG("[patch] stream completion: private final-chunk sequence at main+33a7240/33a7998; empty/continuation paths preserved (DM_STREAM_COMPLETION_FIX=0 disables)");
}
#else
static void eternal_phase_completion_patch(module_t *m) { (void)m; }
#endif
