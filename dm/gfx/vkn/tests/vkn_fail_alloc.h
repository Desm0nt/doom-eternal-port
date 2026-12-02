// [5.5f.7 2.12] A failing allocator for host tests (review 10, 23, 25, 26: the out-of-memory paths). The test links with
// -Wl,--wrap=malloc,--wrap=realloc,--wrap=calloc: every malloc / realloc / calloc of the objects linked (the code under test, the test, the
// mock) comes here and goes on to the real one (libc, or the sanitizer's) unless armed:
//   fa_arm(k, n)   from now, the k-th call (1 = the next one) and the n - 1 after it fail (n = 0: every one from the k-th on)
//   fa_disarm()    nothing fails
//   fa_calls()     calls since the last fa_arm / fa_count (fa_count(): reset the count, nothing armed)
//   fa_failed()    calls that failed since the last fa_arm
// Only the test's own thread is armed (fa_arm takes the calling thread; other threads always pass): a TSan / ASan build has helper threads.
// One include per test executable (it defines the wrappers), after the system headers.
#ifndef VKN_FAIL_ALLOC_H
#define VKN_FAIL_ALLOC_H
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
void *__real_malloc(size_t n);
void *__real_realloc(void *p, size_t n);
void *__real_calloc(size_t a, size_t b);
static _Atomic uint64_t fa_n, fa_k, fa_len, fa_nfail;   // calls counted, the first failing one (0 = none), how many fail (0 = all after)
static _Atomic int fa_on;
static _Atomic unsigned long fa_thr;   // (pthread_t is an unsigned long on glibc)
static inline void fa_arm(uint64_t k, uint64_t n) { fa_thr = (unsigned long)pthread_self(); fa_n = 0; fa_nfail = 0; fa_k = k; fa_len = n; fa_on = 1; }
static inline void fa_count(void) { fa_thr = (unsigned long)pthread_self(); fa_n = 0; fa_nfail = 0; fa_k = 0; fa_on = 1; }
static inline void fa_disarm(void) { fa_on = 0; fa_k = 0; }
static inline uint64_t fa_calls(void) { return fa_n; }
static inline uint64_t fa_failed(void) { return fa_nfail; }
static int fa_fail_now(void) {
    if (!fa_on || (unsigned long)pthread_self() != fa_thr) return 0;
    const uint64_t i = ++fa_n, k = fa_k, len = fa_len;
    if (!k || i < k || (len && i >= k + len)) return 0;
    fa_nfail++;
    return 1;
}
// the test's own file (the test, a mock it includes after this header) allocates through the real allocator: only the code under test (the
// other objects of the link) sees the failures
#define malloc(n) __real_malloc(n)
#define calloc(a, b) __real_calloc(a, b)
#define realloc(p, n) __real_realloc(p, n)
void *__wrap_malloc(size_t n) { return fa_fail_now() ? NULL : __real_malloc(n); }
void *__wrap_realloc(void *p, size_t n) { return fa_fail_now() ? NULL : __real_realloc(p, n); }
void *__wrap_calloc(size_t a, size_t b) { return fa_fail_now() ? NULL : __real_calloc(a, b); }
#endif
