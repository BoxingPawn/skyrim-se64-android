/* R21 par6 step 3: rand row PER-THREAD proof. The UCRT rand state lives in ptd->_rand_state
 * (per thread); guest threads map 1:1 to host threads, so rand64.h's _Thread_local state is
 * the exact transcription and the row needs neither lock nor turn. A process-global state
 * (the "needs a lock" alternative) breaks thread B's deterministic sequence whenever thread
 * A interleaves - that mutant must fail here. */
#include "rand64.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
static uint32_t expect_b[10];
static uint8_t stack_a[256], stack_b[256];
static SeRegion ra[1], rb[1];
static void *runner(void *arg) {
    int which = (int)(intptr_t)arg;
    uint8_t *stack = which ? stack_b : stack_a;
    SeRegion *r = which ? rb : ra;
    SeCpu c; memset(&c, 0, sizeof c);
    r[0].base = 0x1000; r[0].size = sizeof stack_a; r[0].data = stack; r[0].writable = 1;
    c.regions = r; c.region_count = 1;
    uint64_t ret = 0x140001234; c.r[4] = 0x1000 + 16; memcpy(stack + 16, &ret, 8);
    if (which) {
        c.r[1] = 222; se_srand_import64(&c);
        for (int i = 0; i < 10; ++i) {
            c.r[4] = 0x1000 + 16; se_rand_import64(&c);
            if (c.r[0] != expect_b[i]) { fprintf(stderr, "rand row: thread B saw %u, expected %u at %d\n",
                                                 (uint32_t)c.r[0], expect_b[i], i); return (void *)1; }
        }
    } else {
        c.r[1] = 111; se_srand_import64(&c);
        for (int i = 0; i < 400000; ++i) { c.r[4] = 0x1000 + 16; se_rand_import64(&c); }
    }
    return 0;
}
int main(void) {
    uint32_t s = 222;
    for (int i = 0; i < 10; ++i) expect_b[i] = se_rand_step64(&s);
    pthread_t a, b;
    if (pthread_create(&a, 0, runner, (void *)0) || pthread_create(&b, 0, runner, (void *)1)) return 2;
    void *ra_ = 0, *rb_ = 0; pthread_join(a, &ra_); pthread_join(b, &rb_);
    if (ra_ || rb_) return 1;
    puts("{\"rand_row_per_thread_state\":true}");
    return 0;
}
