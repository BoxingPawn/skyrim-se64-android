/* Generalised default-off capsule capture for EVERY guest function (plan 0.3).
 *
 * One capsule row per captured function activation: the complete entry CPU
 * state, the genuine caller return address/RSP boundary, every guest page
 * first touched (read or written) during the call's dynamic extent together
 * with its true pre-image, and the post CPU/memory state at the genuine
 * return. Rows whose dynamic extent dispatched an import or any other
 * non-image target are kept but marked (has_import); they are replay-v1
 * exclusions. An exact entry/step census runs in the same opt-in.
 *
 * Entries are recognised from the instruction stream itself (no static list):
 * a boundary whose RSP dropped by exactly 8 since the previous boundary, whose
 * RIP did not advance by a small inline delta (ordinary pushes are excluded)
 * and whose [RSP] is an image address 1..7 bytes past the previous RIP is the
 * first instruction of a called function. The outermost dispatch of a freshly
 * hooked extent seeds its target the same way, and a tail jump that reuses the
 * top activation's return slot closes that activation first.
 *
 * Pure observation through cloned SeCpu readers: no guest register, flag,
 * memory byte, MXCSR, error or errno value is changed. Partial page closure is
 * explicit (rows keep their truncation flag); replay must reject rows whose
 * dependencies are missing. While a capsule is active the diagnostic memory
 * observer disables block-fast and region-index execution; never use this hook
 * as a performance benchmark or an unmodified concurrent-execution oracle.
 */
#ifndef SE64_FN_CAPTURE64_H
#define SE64_FN_CAPTURE64_H
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>

/* Pinned main-image window: replay v1 maps exactly this image, so only entries
 * and return addresses inside it can become capsules. The census likewise
 * counts main-image entries only (redist module bodies are excluded). */
#ifndef SE_FN_IMAGE_LO64
#define SE_FN_IMAGE_LO64 UINT64_C(0x140000000)
#endif
#ifndef SE_FN_IMAGE_HI64
#define SE_FN_IMAGE_HI64 UINT64_C(0x141770000)
#endif

enum { SE_FN_MAGIC64 = 0x5345464e43415031u, /* "SEFNCAP1" */
       SE_FN_HDR64 = 16, SE_FN_DEPTH64 = 16, SE_FN_SLOTS64 = 1 << 16,
       SE_FN_FLAG_IMPORT64 = 1u, SE_FN_FLAG_TRUNC64 = 2u,
       SE_FN_FLAG_BUDGET64 = 4u, SE_FN_FLAG_DEEP64 = 8u,
       SE_FN_RET_POP_MAX64 = 0x8008 };
typedef struct { uint64_t r[16]; uint8_t xmm[16][16]; uint64_t rip, flags;
                 uint32_t mxcsr, code; } SeFnState64;
_Static_assert(sizeof(SeFnState64) == 408, "native trampoline ABI");
typedef struct { uint64_t address; uint8_t pre[4096]; } SeFnPage64;
typedef struct { uint64_t entry, count; } SeFnTarget64;
typedef struct { uint64_t entry, entries, exclusive; } SeFnCensusRow64;
typedef struct { SeFnCensusRow64 *rows; unsigned used, cap;
                 uint64_t *index; unsigned index_cap; } SeFnCensus64;

typedef struct {
    uint64_t entry, ret, rsp, entry_steps, child_steps;
    uint32_t pages_used, pages_cap, flags;
    SeFnPage64 *pages;
    SeFnState64 pre;
} SeFnFrame64;
typedef struct { uint64_t page, mask; } SeFnSlot64;

typedef struct SeFnCapture64 {
    SeCpu *cpu;
    int (*prior)(SeCpu *);
    SeFnFrame64 frames[SE_FN_DEPTH64];
    unsigned depth;               /* active activation stack size */
    uint64_t active_mask;         /* bit i = frames[i] owns a capsule */
    uint64_t last_rip, last_rsp, seed_entry;
    SeFnSlot64 slots[SE_FN_SLOTS64];
    unsigned live_slots, rebuilds;
    SeShadowPlatform64 shadow;
    int observer_installed, stream_failed;
    FILE *stream;
    uint64_t serial, bytes, rows, steps_observed, steps_attributed;
    uint64_t next_census_check;
    uint64_t dropped_tail, dropped_unwind, dropped_dispatch, dropped_depth;
    uint64_t dropped_budget, dropped_cap, admitted, target_full;
    SeFnTarget64 *targets; unsigned targets_used, targets_cap;
    uint64_t *target_index; unsigned target_index_cap;
    SeFnCensus64 census;
} SeFnCapture64;

/* ---- process configuration: resolved once, cached, default OFF ---- */
typedef struct {
    int enabled, all, per, pages, depth;
    uint64_t budget;
    char file[480];
} SeFnConfig64;
static SeFnConfig64 se_fn_config64;
static int se_fn_config_state64;
static pthread_mutex_t se_fn_config_mutex64 = PTHREAD_MUTEX_INITIALIZER;

/* Opt-in explicit target file: one hexadecimal guest entry per line, loaded
 * once into a process-wide read-only sorted set. SE64_FN_CAPTURE=all admits
 * every in-image entry and loads nothing. A file that cannot be read admits
 * nothing (fail closed); the census is unaffected either way. */
static uint64_t *se_fn_set64;
static unsigned se_fn_set_used64, se_fn_set_cap64;
static int se_fn_set_mode64 = -1;   /* -1 unresolved, 0 file, 1 all */

static inline int se_fn_set_cmp64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}
static inline unsigned se_fn_set_has64(uint64_t entry) {
    if (se_fn_set_mode64 != 0) return 1;      /* "all" or unresolved */
    unsigned lo = 0, hi = se_fn_set_used64;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (se_fn_set64[mid] < entry) lo = mid + 1;
        else hi = mid;
    }
    return lo < se_fn_set_used64 && se_fn_set64[lo] == entry;
}

static inline void se_fn_load_set64(const char *path) {
    FILE *f = fopen(path, "r");
    se_fn_set_mode64 = 0;
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        uint64_t v = strtoull(line, NULL, 16);
        if (!v) continue;
        if (se_fn_set_used64 == se_fn_set_cap64) {
            unsigned cap = se_fn_set_cap64 ? se_fn_set_cap64 * 2 : 1024;
            uint64_t *set = realloc(se_fn_set64, cap * sizeof *set);
            if (!set) break;
            se_fn_set64 = set; se_fn_set_cap64 = cap;
        }
        se_fn_set64[se_fn_set_used64++] = v;
    }
    fclose(f);
    qsort(se_fn_set64, se_fn_set_used64, sizeof *se_fn_set64, se_fn_set_cmp64);
}

static inline int se_fn_config64_get(SeFnConfig64 *out) {
    int state = __atomic_load_n(&se_fn_config_state64, __ATOMIC_ACQUIRE);
    if (state == 0) {
        pthread_mutex_lock(&se_fn_config_mutex64);
        if (!__atomic_load_n(&se_fn_config_state64, __ATOMIC_RELAXED)) {
            SeFnConfig64 cfg;
            memset(&cfg, 0, sizeof cfg);
            cfg.per = 4; cfg.pages = 64; cfg.depth = 8;
            cfg.budget = UINT64_C(6) << 30;
            const char *spec = getenv("SE64_FN_CAPTURE");
            if (spec && *spec && strcmp(spec, "0") && strcmp(spec, "none")) {
                cfg.enabled = 1;
                if (!strcmp(spec, "all")) cfg.all = 1;
                else snprintf(cfg.file, sizeof cfg.file, "%s", spec);
                const char *v;
                if ((v = getenv("SE64_FN_CAPTURE_PER")) && atoi(v) > 0) cfg.per = atoi(v);
                if ((v = getenv("SE64_FN_CAPTURE_PAGES")) && atoi(v) > 0) cfg.pages = atoi(v);
                if ((v = getenv("SE64_FN_CAPTURE_DEPTH")) && atoi(v) > 0) cfg.depth = atoi(v);
                if ((v = getenv("SE64_FN_CAPTURE_BUDGET")) && strtoull(v, 0, 0))
                    cfg.budget = strtoull(v, 0, 0);
            }
            se_fn_config64 = cfg;
            __atomic_store_n(&se_fn_config_state64, 1, __ATOMIC_RELEASE);
        }
        state = __atomic_load_n(&se_fn_config_state64, __ATOMIC_ACQUIRE);
        pthread_mutex_unlock(&se_fn_config_mutex64);
    }
    if (out) *out = se_fn_config64;
    return state == 1 && se_fn_config64.enabled;
}

/* ---- per-CPU registry: heap state survives host-thread exit for the census */
static SeFnCapture64 *se_fn_cpus64[64];
static pthread_mutex_t se_fn_cpu_mutex64 = PTHREAD_MUTEX_INITIALIZER;
static FILE *se_fn_census_stream64;
static pthread_mutex_t se_fn_census_mutex64 = PTHREAD_MUTEX_INITIALIZER;
static int se_fn_exit_registered64;
static __thread SeFnCapture64 *se_fn_tls64;

static inline uint64_t se_fn_mono_ns64(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static inline void se_fn_census_add64(SeFnCensus64 *t, uint64_t entry,
                                      uint64_t entries, uint64_t steps) {
    if (!t->rows) { t->cap = 1024; t->rows = malloc(t->cap * sizeof *t->rows); }
    if (!t->rows) return;
    if (!t->index) { t->index_cap = 1 << 14; t->index = calloc(t->index_cap, sizeof *t->index); }
    if (!t->index) return;
    if (t->used * 2 >= t->index_cap) {
        unsigned cap = t->index_cap;
        while (t->used * 2 >= cap) cap *= 2;
        uint64_t *index = calloc(cap, sizeof *index);
        if (!index) return;
        for (unsigned i = 0; i < t->used; ++i) {
            size_t g = (size_t)((t->rows[i].entry * UINT64_C(0x9e3779b97f4a7c15)) >> 50) & (cap - 1);
            while (index[g]) g = (g + 1) & (cap - 1);
            index[g] = (uint64_t)i + 1;
        }
        free(t->index); t->index = index; t->index_cap = cap;
    }
    size_t h = (size_t)((entry * UINT64_C(0x9e3779b97f4a7c15)) >> 50) & (t->index_cap - 1);
    while (t->index[h]) {
        SeFnCensusRow64 *row = &t->rows[t->index[h] - 1];
        if (row->entry == entry) { row->entries += entries; row->exclusive += steps; return; }
        h = (h + 1) & (t->index_cap - 1);
    }
    if (t->used == t->cap) {
        unsigned cap = t->cap * 2;
        SeFnCensusRow64 *rows = realloc(t->rows, cap * sizeof *rows);
        if (!rows) return;
        t->rows = rows; t->cap = cap;
    }
    t->rows[t->used] = (SeFnCensusRow64){entry, entries, steps};
    t->index[h] = (uint64_t)t->used + 1;
    ++t->used;
}

static inline int se_fn_census_cmp64(const void *a, const void *b) {
    const SeFnCensusRow64 *x = a, *y = b;
    if (x->exclusive != y->exclusive) return x->exclusive > y->exclusive ? -1 : 1;
    if (x->entries != y->entries) return x->entries > y->entries ? -1 : 1;
    return x->entry < y->entry ? -1 : x->entry > y->entry;
}
/* Full merged snapshot: reason, entry, entries, exclusive_steps, share sorted
 * by share. Rewritten in place so a deadline-killed run keeps a recent census. */
static inline void se_fn_census_write64(const char *why) {
    pthread_mutex_lock(&se_fn_census_mutex64);
    if (!se_fn_census_stream64) {
        se_fn_census_stream64 = fopen("fn-census.tsv", "w");
        if (!se_fn_census_stream64) { pthread_mutex_unlock(&se_fn_census_mutex64); return; }
    }
    rewind(se_fn_census_stream64);
    fputs("reason\tentry\tentries\texclusive_steps\tshare\n", se_fn_census_stream64);
    uint64_t total = 0;
    for (unsigned c = 0; c < 64 && se_fn_cpus64[c]; ++c)
        total += se_fn_cpus64[c]->steps_attributed;
    for (unsigned c = 0; c < 64 && se_fn_cpus64[c]; ++c) {
        SeFnCapture64 *s = se_fn_cpus64[c];
        if (!s->census.used) continue;
        qsort(s->census.rows, s->census.used, sizeof *s->census.rows, se_fn_census_cmp64);
        for (unsigned i = 0; i < s->census.used; ++i) {
            SeFnCensusRow64 *row = &s->census.rows[i];
            fprintf(se_fn_census_stream64, "%s\t%llx\t%llu\t%llu\t%.6f\n", why,
                    (unsigned long long)row->entry, (unsigned long long)row->entries,
                    (unsigned long long)row->exclusive,
                    total ? (double)row->exclusive / (double)total : 0.0);
        }
    }
    fprintf(se_fn_census_stream64, "# total_attributed_steps\t%llu\n",
            (unsigned long long)total);
    /* capture-side exclusions, merged across CPUs: the replay-side reasons
     * (import, missing page) are per row; these are per extent. */
    {
        uint64_t sum[12] = {0};
        static const char *const names[12] = {
            "rows", "bytes", "admitted", "dropped_tail", "dropped_unwind",
            "dropped_dispatch", "dropped_depth", "dropped_budget",
            "dropped_cap", "target_full", "rebuilds", "steps_observed"};
        for (unsigned c = 0; c < 64 && se_fn_cpus64[c]; ++c) {
            SeFnCapture64 *x = se_fn_cpus64[c];
            uint64_t v[12] = {x->rows, x->bytes, x->admitted, x->dropped_tail,
                              x->dropped_unwind, x->dropped_dispatch,
                              x->dropped_depth, x->dropped_budget,
                              x->dropped_cap, x->target_full, x->rebuilds,
                              x->steps_observed};
            for (unsigned i = 0; i < 12; ++i) sum[i] += v[i];
        }
        for (unsigned i = 0; i < 12; ++i)
            fprintf(se_fn_census_stream64, "# %s\t%llu\n", names[i],
                    (unsigned long long)sum[i]);
    }
    fflush(se_fn_census_stream64);
    pthread_mutex_unlock(&se_fn_census_mutex64);
}
static inline void se_fn_census_atexit64(void) { se_fn_census_write64("atexit"); }

static inline void se_fn_register_cpu64(SeFnCapture64 *s) {
    pthread_mutex_lock(&se_fn_cpu_mutex64);
    for (unsigned i = 0; i < 64; ++i) {
        if (!se_fn_cpus64[i]) {
            se_fn_cpus64[i] = s;
            if (!se_fn_exit_registered64) {
                se_fn_exit_registered64 = 1;
                atexit(se_fn_census_atexit64);
            }
            break;
        }
    }
    pthread_mutex_unlock(&se_fn_cpu_mutex64);
}

/* ---- shared page table: page -> mask of active frames owning a pre-image */
static inline size_t se_fn_slot_of64(uint64_t page) {
    return (size_t)((page * UINT64_C(0x9e3779b97f4a7c15)) >> 48) & (SE_FN_SLOTS64 - 1);
}
static inline SeFnSlot64 *se_fn_slot_find64(SeFnCapture64 *s, uint64_t page) {
    size_t h = se_fn_slot_of64(page);
    for (unsigned probes = 0; probes < 96; ++probes) {
        SeFnSlot64 *slot = &s->slots[h];
        if (!slot->page && !slot->mask) return NULL;          /* empty: stop */
        if (slot->page == page && slot->mask) return slot;
        h = (h + 1) & (SE_FN_SLOTS64 - 1);
    }
    return NULL;
}
/* Tombstone compaction with rehash: keeps probe chains short over long runs. */
static inline void se_fn_table_rebuild64(SeFnCapture64 *s) {
    SeFnSlot64 live[SE_FN_DEPTH64 * 4096];
    unsigned count = 0;
    ++s->rebuilds;
    for (unsigned i = 0; i < SE_FN_SLOTS64; ++i)
        if (s->slots[i].mask && count < SE_FN_DEPTH64 * 4096)
            live[count++] = s->slots[i];
    memset(s->slots, 0, sizeof s->slots);
    s->live_slots = 0;
    for (unsigned i = 0; i < count; ++i) {
        size_t h = se_fn_slot_of64(live[i].page);
        while (s->slots[h].mask) h = (h + 1) & (SE_FN_SLOTS64 - 1);
        s->slots[h] = live[i];
        ++s->live_slots;
    }
}
static inline SeFnSlot64 *se_fn_slot_insert64(SeFnCapture64 *s, uint64_t page) {
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        size_t h = se_fn_slot_of64(page);
        for (unsigned probes = 0; probes < 96; ++probes) {
            SeFnSlot64 *slot = &s->slots[h];
            if (!slot->mask) {                       /* empty or dead: reuse */
                if (!slot->page) ++s->live_slots;
                slot->page = page;
                return slot;
            }
            h = (h + 1) & (SE_FN_SLOTS64 - 1);
        }
        if (attempt == 0) se_fn_table_rebuild64(s);
    }
    return NULL;
}
static inline void se_fn_slot_drop64(SeFnCapture64 *s, uint64_t page, unsigned bit) {
    SeFnSlot64 *slot = se_fn_slot_find64(s, page);
    if (!slot || !(slot->mask & (UINT64_C(1) << bit))) return;
    slot->mask &= ~(UINT64_C(1) << bit);
    if (!slot->mask) { slot->page = 0; --s->live_slots; }
}

/* Detached reader: no observer recursion, no region gate, no guest error. */
static inline int se_fn_snapshot64(const SeCpu *c, uint64_t addr, unsigned n,
                                   uint64_t *value, uint8_t *page_out) {
    SeCpu peek = *c;
    peek.error = 0; peek.platform_context = 0; peek.safepoint = 0;
    peek.region_gate = 0; peek.region_count_shared = 0;
    if (value) *value = se_load(&peek, addr, n);
    if (page_out) {
        const uint8_t *p = se_ptr(&peek, addr & ~UINT64_C(4095), 4096, 0);
        if (!p || peek.error) return 0;
        memcpy(page_out, p, 4096);
    }
    return !peek.error;
}

static inline void se_fn_page_add64(const SeCpu *c, SeFnCapture64 *s, uint64_t addr) {
    uint64_t page = addr & ~UINT64_C(4095);
    SeFnSlot64 *slot = se_fn_slot_find64(s, page);
    uint64_t need = s->active_mask & ~(slot ? slot->mask : 0);
    if (!need) return;                       /* fast path: one lookup */
    uint8_t pre[4096];
    if (!se_fn_snapshot64(c, page, 0, NULL, pre)) {
        for (unsigned i = 0; i < s->depth; ++i)
            if (need & (UINT64_C(1) << i)) s->frames[i].flags |= SE_FN_FLAG_TRUNC64;
        return;
    }
    if (!slot && !(slot = se_fn_slot_insert64(s, page))) {
        ++s->target_full;
        for (unsigned i = 0; i < s->depth; ++i)
            if (need & (UINT64_C(1) << i)) s->frames[i].flags |= SE_FN_FLAG_TRUNC64;
        return;
    }
    SeFnConfig64 cfg;
    se_fn_config64_get(&cfg);
    for (unsigned i = 0; i < s->depth; ++i) {
        uint64_t bit = UINT64_C(1) << i;
        if (!(need & bit)) continue;
        SeFnFrame64 *f = &s->frames[i];
        if (f->pages_used >= (unsigned)cfg.pages) { f->flags |= SE_FN_FLAG_TRUNC64; continue; }
        if (f->pages_used == f->pages_cap) {
            unsigned cap = f->pages_cap ? f->pages_cap * 2 : 8;
            if (cap > (unsigned)cfg.pages) cap = (unsigned)cfg.pages;
            SeFnPage64 *pages = realloc(f->pages, cap * sizeof *pages);
            if (!pages) { f->flags |= SE_FN_FLAG_TRUNC64; continue; }
            f->pages = pages; f->pages_cap = cap;
        }
        SeFnPage64 *p = &f->pages[f->pages_used++];
        p->address = page;
        memcpy(p->pre, pre, 4096);
        slot->mask |= bit;
    }
}

/* Diagnostic memory observer installed while at least one capsule is active. */
static inline void se_fn_memory_observe64(SeCpu *c, uint64_t a, size_t n, int w,
                                          const uint8_t *p) {
    (void)w; (void)p;
    SeShadowPlatform64 *sh = se_shadow_platform64(c);
    SeFnCapture64 *s = sh ? (SeFnCapture64 *)sh->observer_state : NULL;
    if (!s || !s->active_mask || s->cpu != c) return;
    uint64_t first = a & ~UINT64_C(4095);
    uint64_t last = (a + (n ? n : 1) - 1) & ~UINT64_C(4095);
    unsigned span = (unsigned)((last - first) >> 12);
    if (span > 3) {
        for (unsigned i = 0; i < s->depth; ++i)
            if (s->active_mask & (UINT64_C(1) << i))
                s->frames[i].flags |= SE_FN_FLAG_TRUNC64;
        span = 3;
    }
    for (unsigned i = 0; i <= span; ++i) se_fn_page_add64(c, s, first + ((uint64_t)i << 12));
}

/* ---- per-target admission (per CPU) ---- */
static inline int se_fn_target_admit64(SeFnCapture64 *s, uint64_t entry,
                                       unsigned per) {
    if (!s->targets) {
        s->targets_cap = 1024;
        s->targets = malloc(s->targets_cap * sizeof *s->targets);
        s->target_index_cap = 1 << 14;
        s->target_index = calloc(s->target_index_cap, sizeof *s->target_index);
    }
    if (!s->targets || !s->target_index) return 0;
    if (s->targets_used * 2 >= s->target_index_cap) {
        unsigned cap = s->target_index_cap;
        while (s->targets_used * 2 >= cap) cap *= 2;
        uint64_t *index = calloc(cap, sizeof *index);
        if (!index) return 0;
        for (unsigned i = 0; i < s->targets_used; ++i) {
            size_t g = (size_t)((s->targets[i].entry * UINT64_C(0x9e3779b97f4a7c15)) >> 50) & (cap - 1);
            while (index[g]) g = (g + 1) & (cap - 1);
            index[g] = (uint64_t)i + 1;
        }
        free(s->target_index); s->target_index = index; s->target_index_cap = cap;
    }
    size_t h = (size_t)((entry * UINT64_C(0x9e3779b97f4a7c15)) >> 50) & (s->target_index_cap - 1);
    while (s->target_index[h]) {
        SeFnTarget64 *t = &s->targets[s->target_index[h] - 1];
        if (t->entry == entry) {
            if (t->count >= per) return 0;
            ++t->count;
            return 1;
        }
        h = (h + 1) & (s->target_index_cap - 1);
    }
    if (s->targets_used == s->targets_cap) {
        unsigned cap = s->targets_cap * 2;
        SeFnTarget64 *targets = realloc(s->targets, cap * sizeof *targets);
        if (!targets) return 0;
        s->targets = targets; s->targets_cap = cap;
    }
    s->targets[s->targets_used] = (SeFnTarget64){entry, 1};
    s->target_index[h] = (uint64_t)s->targets_used + 1;
    ++s->targets_used;
    return 1;
}

static inline void se_fn_pack64(SeFnState64 *dst, const SeCpu *c) {
    memcpy(dst->r, c->r, 128);
    memcpy(dst->xmm, c->xmm, 256);
    dst->rip = c->rip; dst->flags = c->flags;
    dst->mxcsr = c->mxcsr; dst->code = (uint32_t)c->error;
}

static inline int se_fn_stream_open64(SeFnCapture64 *s, const SeCpu *c) {
    if (s->stream || s->stream_failed) return s->stream != NULL;
    uint64_t tid = 0;
    if (c->gs_base <= UINT64_MAX - 0x48)
        if (!se_fn_snapshot64(c, c->gs_base + 0x48, 8, &tid, NULL)) tid = 0;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        char path[96];
        if (attempt)
            snprintf(path, sizeof path, "fn-capture-%llx-%u.bin",
                     (unsigned long long)tid, attempt);
        else
            snprintf(path, sizeof path, "fn-capture-%llx.bin", (unsigned long long)tid);
        FILE *f = fopen(path, "wbx");
        if (f) { s->stream = f; return 1; }
        if (errno != EEXIST) break;
    }
    s->stream_failed = 1;
    return 0;
}

/* Write one completed row at the genuine return. */
static inline void se_fn_row_write64(SeFnCapture64 *s, SeFnFrame64 *f, const SeCpu *c) {
    if (!se_fn_stream_open64(s, c)) return;
    SeFnState64 post;
    se_fn_pack64(&post, c);
    struct timespec ts = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t serial = s->serial + 1;
    uint64_t h[SE_FN_HDR64] = {
        SE_FN_MAGIC64, serial, f->entry, f->flags, f->pages_used,
        f->entry_steps, c->steps, c->gs_base, c->defined_flags, f->ret, f->rsp,
        (uint64_t)ts.tv_sec, (uint64_t)ts.tv_nsec, s->rows, f->child_steps, 0};
    uint64_t bytes = sizeof h + 2 * sizeof(SeFnState64);
    int good = fwrite(h, 1, sizeof h, s->stream) == sizeof h &&
               fwrite(&f->pre, 1, sizeof f->pre, s->stream) == sizeof f->pre &&
               fwrite(&post, 1, sizeof post, s->stream) == sizeof post;
    uint8_t scratch[4096];
    for (unsigned i = 0; i < f->pages_used && good; ++i) {
        SeFnPage64 *p = &f->pages[i];
        uint64_t readable = se_fn_snapshot64(c, p->address, 0, NULL, scratch) ? 1 : 0;
        good = fwrite(&p->address, 1, 8, s->stream) == 8 &&
               fwrite(&readable, 1, 8, s->stream) == 8 &&
               fwrite(p->pre, 1, 4096, s->stream) == 4096;
        bytes += 16 + 4096;
        if (good && readable) {
            good = fwrite(scratch, 1, 4096, s->stream) == 4096;
            bytes += 4096;
        }
    }
    fflush(s->stream);
    if (good) { s->serial = serial; s->bytes += bytes; ++s->rows; }
    else { fclose(s->stream); s->stream = NULL; }
}

/* End one activation: exclusive-step attribution plus row completion.
 * kind: 0 genuine return, 1 tail replacement, 2 unwind/stack discard,
 * 3 extent ended at its dispatch boundary without a return. */
static inline void se_fn_pop64(SeFnCapture64 *s, SeCpu *c, unsigned kind) {
    SeFnFrame64 *f = &s->frames[s->depth - 1];
    unsigned bit = s->depth - 1;
    uint64_t inclusive = c->steps - f->entry_steps;
    uint64_t exclusive = inclusive - f->child_steps;
    se_fn_census_add64(&s->census, f->entry, 0, exclusive);
    s->steps_attributed += exclusive;
    if (s->depth > 1) s->frames[s->depth - 2].child_steps += inclusive;
    if (s->active_mask & (UINT64_C(1) << bit)) {
        if (kind == 0) se_fn_row_write64(s, f, c);
        else if (kind == 1) ++s->dropped_tail;
        else if (kind == 2) ++s->dropped_unwind;
        else ++s->dropped_dispatch;
        s->active_mask &= ~(UINT64_C(1) << bit);
        for (unsigned i = 0; i < f->pages_used; ++i) se_fn_slot_drop64(s, f->pages[i].address, bit);
    }
    f->flags = 0; f->pages_used = 0;   /* keep the page arena for reuse */
    --s->depth;
    if (!s->active_mask && s->observer_installed) {
        if (c->platform_context == &s->shadow) c->platform_context = s->shadow.original;
        s->observer_installed = 0;
        memset(&s->shadow, 0, sizeof s->shadow);
    }
}

static inline void se_fn_push64(SeFnCapture64 *s, SeCpu *c, uint64_t entry) {
    SeFnConfig64 cfg;
    se_fn_config64_get(&cfg);
    /* A tail jump reuses this activation's return slot: close the old frame. */
    if (s->depth && s->frames[s->depth - 1].rsp == c->r[4]) {
        uint64_t ret = 0;
        if (se_fn_snapshot64(c, c->r[4], 8, &ret, NULL) &&
            ret == s->frames[s->depth - 1].ret)
            se_fn_pop64(s, c, 1);
    }
    if (s->depth >= SE_FN_DEPTH64) { ++s->dropped_depth; return; }
    SeFnFrame64 *f = &s->frames[s->depth];
    uint64_t ret = 0;
    if (!se_fn_snapshot64(c, c->r[4], 8, &ret, NULL)) ret = 0;
    f->entry = entry; f->ret = ret; f->rsp = c->r[4];
    f->entry_steps = c->steps; f->child_steps = 0; f->flags = 0; f->pages_used = 0;
    se_fn_census_add64(&s->census, entry, 1, 0);
    int capture = 0;
    if (ret >= SE_FN_IMAGE_LO64 && ret < SE_FN_IMAGE_HI64 && se_fn_set_has64(entry)) {
        if (s->bytes >= cfg.budget) { ++s->dropped_budget; f->flags |= SE_FN_FLAG_BUDGET64; }
        else if (s->depth >= (unsigned)cfg.depth) { ++s->dropped_depth; f->flags |= SE_FN_FLAG_DEEP64; }
        else if (se_fn_target_admit64(s, entry, (unsigned)cfg.per)) capture = 1;
        else ++s->dropped_cap;
    }
    if (capture) {
        se_fn_pack64(&f->pre, c);
        s->active_mask |= UINT64_C(1) << s->depth;
        if (!s->observer_installed) {
            memset(&s->shadow, 0, sizeof s->shadow);
            s->shadow.magic = SE_SHADOW_CONTEXT_MAGIC64;
            s->shadow.original = c->platform_context;
            s->shadow.observer = se_fn_memory_observe64;
            s->shadow.observer_state = s;
            s->shadow.owner = c;
            c->platform_context = &s->shadow;
            s->observer_installed = 1;
        }
        /* Entry closure: the return-slot page and the TEB page must exist for
         * the native replay even if the extent never touches them again. */
        se_fn_page_add64(c, s, c->r[4]);
        if (c->gs_base >= 4096) se_fn_page_add64(c, s, c->gs_base);
        ++s->admitted;
    }
    ++s->depth;
}

static inline void se_fn_observe64(SeCpu *c, SeFnCapture64 *s) {
    ++s->steps_observed;
    while (s->depth) {
        SeFnFrame64 *top = &s->frames[s->depth - 1];
        if (c->rip == top->ret && c->r[4] > top->rsp &&
            c->r[4] - top->rsp <= SE_FN_RET_POP_MAX64) {
            se_fn_pop64(s, c, 0);          /* genuine caller return */
            continue;
        }
        if (c->r[4] > top->rsp + SE_FN_RET_POP_MAX64) {
            se_fn_pop64(s, c, 2);          /* longjmp/SEH/stack switch */
            continue;
        }
        break;
    }
    uint64_t entry = 0;
    if (s->seed_entry) {
        if (c->rip == s->seed_entry) entry = c->rip;
        s->seed_entry = 0;
    } else if (c->r[4] == s->last_rsp - 8 &&
               (c->rip < s->last_rip || c->rip - s->last_rip > 15) &&
               c->rip >= SE_FN_IMAGE_LO64 && c->rip < SE_FN_IMAGE_HI64) {
        uint64_t resume = 0;
        if (se_fn_snapshot64(c, c->r[4], 8, &resume, NULL) &&
            resume > s->last_rip && resume - s->last_rip <= 7 &&
            resume >= SE_FN_IMAGE_LO64 && resume < SE_FN_IMAGE_HI64)
            entry = c->rip;
    }
    s->last_rip = c->rip;
    s->last_rsp = c->r[4];
    if (entry) se_fn_push64(s, c, entry);
    if (!s->depth && s->steps_observed >= s->next_census_check) {
        s->next_census_check = s->steps_observed + (UINT64_C(1) << 26);
        se_fn_census_write64("periodic");
    }
}

static inline int se_fn_capture_step64(SeCpu *c) {
    int saved_errno = errno;
    SeFnCapture64 *s = se_fn_tls64;
    if (s && s->cpu == c) se_fn_observe64(c, s);
    errno = saved_errno;
    return s && s->prior ? s->prior(c) : SE_OK;
}

typedef struct { int active; int (*prior)(SeCpu *); } SeFnCaptureScope64;

/* Called from every routed dispatch (see cartpose_diag64.h): marks active
 * capsules whose extent dispatched an import, and installs the safepoint hook
 * exactly once per hooked extent. */
static inline void se_fn_capture_begin64(SeCpu *c, uint64_t target,
                                         SeFnCaptureScope64 *scope) {
    scope->active = 0;
    if (!c || !se_fn_config64_get(NULL)) return;
    int saved_errno = errno;
    SeFnCapture64 *s = se_fn_tls64;
    if (!s) {
        s = calloc(1, sizeof *s);
        if (s) { se_fn_tls64 = s; se_fn_register_cpu64(s); }
    }
    if (!s) { errno = saved_errno; return; }
    if (se_fn_set_mode64 < 0) {
        if (se_fn_config64.all) se_fn_set_mode64 = 1;
        else if (se_fn_config64.file[0]) se_fn_load_set64(se_fn_config64.file);
        else se_fn_set_mode64 = 1;
    }
    if (s->cpu != c) {           /* new CPU on this host thread: fresh stack */
        for (unsigned i = 0; i < SE_FN_DEPTH64; ++i) free(s->frames[i].pages);
        memset(s->frames, 0, sizeof s->frames);
        s->depth = 0; s->active_mask = 0; s->cpu = c; s->observer_installed = 0;
        memset(s->slots, 0, sizeof s->slots);
        s->last_rip = 0; s->last_rsp = 0; s->seed_entry = 0;
    }
    if (target && (target < SE_FN_IMAGE_LO64 || target >= SE_FN_IMAGE_HI64)) {
        for (unsigned i = 0; i < s->depth; ++i)
            if (s->active_mask & (UINT64_C(1) << i))
                s->frames[i].flags |= SE_FN_FLAG_IMPORT64;
    }
    if (c->safepoint == se_fn_capture_step64) { errno = saved_errno; return; }
    scope->prior = c->safepoint;
    s->prior = c->safepoint;
    c->safepoint = se_fn_capture_step64;
    scope->active = 1;
    if (target >= SE_FN_IMAGE_LO64 && target < SE_FN_IMAGE_HI64)
        s->seed_entry = target;
    s->last_rip = 0; s->last_rsp = 0;
    errno = saved_errno;
}

static inline void se_fn_capture_end64(SeCpu *c, SeFnCaptureScope64 *scope, int status) {
    if (!scope->active) return;
    int saved_errno = errno;
    SeFnCapture64 *s = se_fn_tls64;
    if (s && s->cpu == c) {
        while (s->depth) se_fn_pop64(s, c, status ? 2 : 3);
        if (s->observer_installed) {
            if (c->platform_context == &s->shadow) c->platform_context = s->shadow.original;
            s->observer_installed = 0;
            memset(&s->shadow, 0, sizeof s->shadow);
        }
        s->seed_entry = 0;
    }
    if (c->safepoint == se_fn_capture_step64) c->safepoint = scope->prior;
    scope->active = 0;
    errno = saved_errno;
}
#endif
