/* R21 se64-glm-d3dmap1: opt-in permanent identity "chunk" regions over the host mappings that
 * contain D3D11 Map slices (SE64_D3D11_MAP_CHUNKS=1, default OFF = byte-identical).
 *
 * The device problem (o13a '2abwq12', ~4,345 map_slow/frame of ~4,433 served Maps): a DYNAMIC
 * buffer's Map(WRITE_DISCARD) returns a fresh slice of the donor DXVK's host-visible chunk; the
 * slice's memory is not a published guest region, so the '2b' route parks the Map, re-takes the
 * process turn and publishes a per-slice identity window (se64_nt_supersede + se_heap_map +
 * se_execution_refresh under the regions_gate wrlock) - ~95k turn re-takes/s on the critical
 * thread. HOST census (d3d11/bench_d3dmap_slice64.c, real donor DXVK on llvmpipe): ALL slices of
 * an 80-buffer working set live in ONE 64 MiB VMA, and 99.8 % of later Maps would already be
 * covered if the containing 64 MiB-aligned VMA piece had been published once.
 *
 * This header is the whole chunk law, free of any D3D11 types so HOST contracts compile it
 * without the donor headers:
 *   - a chunk is the 64 MiB-aligned piece of the /proc/self/maps VMA that contains a Map slice,
 *     clamped to the VMA end and to SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES (256 MiB since drvsmall;
 *     was 64 MiB), so the existing driver-side publish laws (identity check, supersede of overlapping
 *     stale windows, the identity-window size cap, the regions_gate wrlock) apply UNCHANGED to the chunk publication;
 *   - the chunk table is bridge-private state, mutated only under the embedding's bridge mutex;
 *     registering a chunk takes ONE native reference on the anchor resource (the buffer whose
 *     slice founded it) that is released only at provider teardown, so the chunk's underlying
 *     device memory can never be freed or munmapped while its region is published - no revoke,
 *     no refcount-zero transition, nothing for a turn-free serve to race;
 *   - the turn-free serve test is a pure reader pair: the chunk table says "a permanent region
 *     covers [at,at+bytes) process-wide" and the CPU's region snapshot says "this CPU can resolve
 *     it" (se_d3d11_region_covers64 scans c->regions exactly like the d3dtf4 tf_region_present64,
 *     but containment-based). No registry mutation, no /proc read, no native call on that path;
 *   - pieces that can never become chunks (table full, publish declined by the caller, VMA not
 *     found) are remembered in a small decline cache so the slow path never re-reads
 *     /proc/self/maps for them (the per-slice law serves those Maps exactly as with the option
 *     OFF). Counters (maps_reads, publishes, declines, serves) are plain fields under the same
 *     mutex - the check asserts them.
 *
 * Deviations under the opt-in (default OFF keeps today's exact behaviour): a published chunk also
 * covers FOREIGN spans of the same VMA piece (other buffers' slices, free pool memory), so a
 * guest write beyond its own slice but inside the VMA lands in mapped pool memory instead of
 * stopping SE_MEMORY - the Windows behaviour (the driver's slice pool is one mapping), never
 * produced by a well-formed original sequence. Stale per-slice windows inside a published chunk
 * are superseded by the driver's publish law exactly once; their later revoke is accepted by the
 * existing se64_nt_superseded_take64 law, and windows whose slice lies in a registered chunk
 * never revoke per-slice at all (the embedding skips the hook - se_d3d11_chunk_registered64).
 */
#ifndef SE64_D3D11_MAP_CHUNKS64_H
#define SE64_D3D11_MAP_CHUNKS64_H
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../runtime.h"

#define SE_D3D11_MAP_CHUNKS_MAX 64u
#define SE_D3D11_MAP_CHUNK_PIECE UINT64_C(0x10000000) /* == SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES (256 MiB; guest_bridge.hpp asserts) */
#define SE_D3D11_MAP_CHUNK_DECLINED_MAX 32u

typedef struct {
    uint64_t base, end; /* the published permanent identity region [base,end) */
    void *anchor;       /* the native resource reference that pins the chunk's memory (bridge releases at teardown) */
} SeD3D11MapChunk;

typedef struct {
    SeD3D11MapChunk chunks[SE_D3D11_MAP_CHUNKS_MAX];
    uint64_t declined[SE_D3D11_MAP_CHUNK_DECLINED_MAX][2]; /* VMA pieces that stay on the per-slice law */
    unsigned count, declined_count;
    int armed;             /* env resolved once (0 = the whole header is inert) */
    int arm_resolved;
    uint64_t maps_reads;   /* /proc/self/maps reads (slow path only) */
    uint64_t publishes, serves, register_failures;
    uint64_t straddles, oversize_declines; /* d3dmap2: refused straddling slices, pieces > the publish cap */
} SeD3D11MapChunks;

/* Arming: SE64_D3D11_MAP_CHUNKS=1 (exact '1') AND the embedding passes identity_on (its own
 * identity-window law) AND none of the profiles with their own Map law is set. Resolved once;
 * every other function returns the OFF answer while !armed, so the OFF path is byte-identical. */
/* root (2026-11-16): the device app forwards only allow-listed env keys (libmain se64_env_override.h) and
 * SE64_D3D11_MAP_CHUNKS is not in the shipped list, so the profile key would be dropped silently. Same arming
 * also via a run-dir switch file `se64.mapchunks` next to the live-control file (the se64.ntfence pattern of
 * the driver): read once, at the first arming query. */
static int se_d3d11_run_switch64(const char *leaf) { /* leaf <= 31 chars, e.g. "se64.mapchunks" */
    static const char *const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
    size_t ln = strlen(leaf);
    if (ln > 31) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        const char *p = getenv(names[i]);
        size_t n = p ? strlen(p) : 0;
        if (n < 8 || n > 480 || strcmp(p + n - 8, "se64.ctl")) continue;
        char path[512];
        memcpy(path, p, n - 8);
        memcpy(path + n - 8, leaf, ln + 1);
        if (!access(path, R_OK)) return 1;
    }
    return 0;
}
static int se_d3d11_chunks_switch_file64(void) { return se_d3d11_run_switch64("se64.mapchunks"); }
static int se_d3d11_chunks_arm64(SeD3D11MapChunks *t, int identity_on) {
    if (t->arm_resolved) return t->armed;
    t->arm_resolved = 1;
    const char *v = getenv("SE64_D3D11_MAP_CHUNKS");
    int want = (v && v[0] == '1' && !v[1]) || se_d3d11_chunks_switch_file64();
    int foreign = getenv("SE64_D3D11_PERMANENT_WINDOWS") || getenv("SE64_LANE_D3D11_MAP") ||
                  getenv("SE64_CAPTURE_INITIAL_TEXTURES");
    t->armed = want && identity_on && !foreign;
    if (t->armed)
        fprintf(stderr, "d3d11_map_chunks armed=1 max=%u piece=0x%llx\n", SE_D3D11_MAP_CHUNKS_MAX,
                (unsigned long long)SE_D3D11_MAP_CHUNK_PIECE);
    return t->armed;
}

/* Bridge-table membership: does a REGISTERED chunk cover [at,at+bytes)? Pure reader of state the
 * caller serializes (bridge mutex). Answering 1 means a permanent region covers the range
 * process-wide; the caller additionally checks its own CPU snapshot before serving turn-free. */
static inline __attribute__((always_inline)) int se_d3d11_chunk_registered64(const SeD3D11MapChunks *t, uint64_t at, uint64_t bytes) {
    if (__builtin_expect(!t->armed || at > UINT64_MAX - bytes, 0)) return 0;
    const unsigned n = t->count;
    if (__builtin_expect(!n, 0)) return 0;
    const uint64_t end = at + bytes;
    if (__builtin_expect(at >= t->chunks[0].base && end <= t->chunks[0].end, 1)) return 1;
    for (unsigned i = 1u; i < n; ++i)
        if (at >= t->chunks[i].base && end <= t->chunks[i].end) return 1;
    return 0;
}

/* CPU-snapshot coverage: can THIS cpu resolve [at,at+bytes) through a writable identity region?
 * The same reader shape as the d3dtf4 tf_region_present64 (c->regions/c->region_count snapshot),
 * generalized to containment with the identity data==base law. */
/* R21 se64-opus-hotpath2: validated cached-index lookups over THIS cpu's snapshot. Only region
 * INDICES are cached (per thread, SE_D3D11_REGION_HINTS64 slots, round-robin fill); on use the index
 * is checked < the live c->region_count and the live descriptor c->regions[i] is re-read and must
 * satisfy the SAME predicate as the scan, so a swap-removed/moved/appended region just misses and
 * the unchanged linear scan decides. The answer is therefore exactly the scan's (any satisfying
 * region answers 1). Same view as before: the cpu snapshot, no gate. SE64_D3D11_REGION_NOHINT64 at
 * compile time restores the plain scan. */
#define SE_D3D11_REGION_HINTS64 4u
#ifdef SE64_BRIDGE_PTR64_H
typedef SeBridgeRegionHints64 SeD3D11RegionHints64;
#define se_d3d11_covers_hints_ptr64() (&se_bridge_tls_ptr64()->covers_hints)
#define se_d3d11_exact_hints_ptr64() (&se_bridge_tls_ptr64()->exact_hints)
#else
typedef struct { size_t idx[SE_D3D11_REGION_HINTS64]; unsigned next; } SeD3D11RegionHints64;
static __thread SeD3D11RegionHints64 se_d3d11_covers_hints64;
static __thread SeD3D11RegionHints64 se_d3d11_exact_hints64;
#define se_d3d11_covers_hints_ptr64() (&se_d3d11_covers_hints64)
#define se_d3d11_exact_hints_ptr64() (&se_d3d11_exact_hints64)
#endif
static inline int se_d3d11_region_covers_one64(const SeRegion *r, uint64_t at, uint64_t bytes) {
    if (r->base > UINT64_MAX - r->size || !r->writable) return 0;
    if (r->data != (uint8_t *)(uintptr_t)r->base) return 0; /* identity windows only */
    return at >= r->base && at + bytes <= r->base + r->size;
}
static inline int se_d3d11_region_exact_one64(const SeRegion *r, const uint8_t *data, uint64_t bytes) {
    return r->base == (uint64_t)(uintptr_t)data && r->size == bytes && r->data == data;
}
static inline void se_d3d11_region_hint_store64(SeD3D11RegionHints64 *h, size_t i) {
    h->idx[h->next++ & (SE_D3D11_REGION_HINTS64 - 1u)] = i;
}
/* R21 se64-opus-hotpath3: compile-time call/scan census for the contract only
 * (-DSE64_D3D11_REGION_COUNT64; never set by build-guest-bridges.sh = no code in the device DSO). */
#ifdef SE64_D3D11_REGION_COUNT64
static unsigned long long se_d3d11_rc_covers_calls64, se_d3d11_rc_covers_steps64,
    se_d3d11_rc_exact_calls64, se_d3d11_rc_exact_steps64;
#define SE_D3D11_RC64(x) (++(x))
#else
#define SE_D3D11_RC64(x) ((void)0)
#endif
static int se_d3d11_region_covers64(const SeCpu *c, uint64_t at, uint64_t bytes) {
    if (!c || at > UINT64_MAX - bytes) return 0;
    const size_t count = c->region_count;
    SE_D3D11_RC64(se_d3d11_rc_covers_calls64);
#ifndef SE64_D3D11_REGION_NOHINT64
    SeD3D11RegionHints64 *h = se_d3d11_covers_hints_ptr64();
    for (unsigned k = 0; k < SE_D3D11_REGION_HINTS64; ++k) {
        const size_t i = h->idx[k];
        if (i < count && se_d3d11_region_covers_one64(&c->regions[i], at, bytes)) return 1;
    }
#endif
    for (size_t i = 0; i < count; ++i)
        if (SE_D3D11_RC64(se_d3d11_rc_covers_steps64), se_d3d11_region_covers_one64(&c->regions[i], at, bytes)) {
#ifndef SE64_D3D11_REGION_NOHINT64
            se_d3d11_region_hint_store64(h, i);
#endif
            return 1;
        }
    return 0;
}
/* The d3dtf4 tf_region_present64 predicate (exact base/size/data match), same hint discipline. */
static int se_d3d11_region_exact64(const SeCpu *c, const uint8_t *data, uint64_t bytes) {
    const size_t count = c->region_count;
    SE_D3D11_RC64(se_d3d11_rc_exact_calls64);
#ifndef SE64_D3D11_REGION_NOHINT64
    SeD3D11RegionHints64 *h = se_d3d11_exact_hints_ptr64();
    for (unsigned k = 0; k < SE_D3D11_REGION_HINTS64; ++k) {
        const size_t i = h->idx[k];
        if (i < count && se_d3d11_region_exact_one64(&c->regions[i], data, bytes)) return 1;
    }
#endif
    for (size_t i = 0; i < count; ++i)
        if (SE_D3D11_RC64(se_d3d11_rc_exact_steps64), se_d3d11_region_exact_one64(&c->regions[i], data, bytes)) {
#ifndef SE64_D3D11_REGION_NOHINT64
            se_d3d11_region_hint_store64(h, i);
#endif
            return 1;
        }
    return 0;
}

/* R21 se64-opus-d3dmap2 (Odin arm O14 stop): the piece is NO LONGER a 64 MiB grid cut of the VMA.
 * O14: one rw VMA [0x6b8bfd8000, +64 MiB+160 KiB) was cut on the grid into two adjacent chunk
 * regions; a slice that crossed the cut was covered by NO single region, so the bridge re-published
 * the 160 KiB piece (the driver's supersede swapped the chunk for an identical one) and the driver's
 * post-Map se_ptr(data, ByteWidth) on the turn-bound child path failed -> SE_TARGET (error=3).
 * A guest access, too, must resolve inside ONE region (se_ptr never spans two). The law now:
 *   - the candidate piece is the WHOLE rw VMA that contains `at`, minus already registered chunks
 *     and declined ranges (the gap of the VMA around `at`, bounded by them). A native mapping is
 *     never split across VMAs (VMAs are maximal), so a slice of a mapping lies inside one VMA;
 *   - the caller publishes the piece only if it fits SE_D3D11_MAP_CHUNK_PIECE (== the driver's
 *     identity-window cap SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES) AND contains the whole slice;
 *     otherwise the piece is DECLINED for good and every Map inside it keeps the per-slice law
 *     (never both laws over one range).
 * Returns 1 with [*base,*end) set, 0 when no usable VMA exists. */
static int se_d3d11_chunk_compute64(SeD3D11MapChunks *t, uint64_t at, uint64_t *base, uint64_t *end) {
    if (!t->armed || !base || !end) return 0;
    ++t->maps_reads;
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[8192];
    uint64_t best_start = 0, best_end = 0;
    int found = 0;
    size_t fill = 0;
    while (!found) {
        ssize_t n = read(fd, buf + fill, sizeof buf - fill - 1);
        if (n <= 0) break;
        size_t have = fill + (size_t)n;
        buf[have] = 0;
        char *line = buf, *stop;
        while ((stop = strchr(line, '\n')) != NULL) {
            *stop = 0;
            unsigned long long a, b;
            char perms[8];
            if (!found && sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 && at >= a && at < b &&
                perms[0] == 'r' && perms[1] == 'w') {
                best_start = (uint64_t)a; best_end = (uint64_t)b; found = 1;
            }
            line = stop + 1;
        }
        size_t used = (size_t)(line - buf);
        memmove(buf, line, have - used);
        fill = have - used;
        if (fill + 1 >= sizeof buf) break; /* an absurd single line: give up */
    }
    close(fd);
    if (!found) return 0;
    /* clip to the gap around `at` between registered chunks / declined ranges */
    for (unsigned i = 0; i < t->count; ++i) {
        uint64_t rb = t->chunks[i].base, re = t->chunks[i].end;
        if (at >= rb && at < re) return 0; /* caller handles registered coverage first */
        if (re <= at && re > best_start) best_start = re;
        if (rb > at && rb < best_end) best_end = rb;
    }
    for (unsigned i = 0; i < t->declined_count; ++i) {
        uint64_t rb = t->declined[i][0], re = t->declined[i][1];
        if (at >= rb && at < re) return 0;
        if (re <= at && re > best_start) best_start = re;
        if (rb > at && rb < best_end) best_end = rb;
    }
    if (best_end <= best_start) return 0;
    *base = best_start;
    *end = best_end;
    return 1;
}

/* Does a REGISTERED chunk intersect [at,at+bytes) without containing it? Such a range can be
 * served by no single region; publishing it per-slice would make the driver's supersede delete
 * the permanent chunk (identity, unowned, outside the aperture = looks stale). Never publish it. */
static int se_d3d11_chunk_straddles64(const SeD3D11MapChunks *t, uint64_t at, uint64_t bytes) {
    if (!t->armed || !bytes || at > UINT64_MAX - bytes) return 0;
    for (unsigned i = 0; i < t->count; ++i) {
        const SeD3D11MapChunk *k = &t->chunks[i];
        if (at < k->end && k->base < at + bytes && !(at >= k->base && at + bytes <= k->end)) return 1;
    }
    return 0;
}

/* Remember a piece that must stay on the per-slice law (never a chunk). Idempotent, bounded. */
static void se_d3d11_chunk_decline64(SeD3D11MapChunks *t, uint64_t base, uint64_t end) {
    if (!t->armed || !base || !end) return;
    for (unsigned i = 0; i < t->declined_count; ++i)
        if (t->declined[i][0] == base && t->declined[i][1] == end) return;
    if (t->declined_count < SE_D3D11_MAP_CHUNK_DECLINED_MAX) {
        t->declined[t->declined_count][0] = base;
        t->declined[t->declined_count][1] = end;
        ++t->declined_count;
    }
}
static int se_d3d11_chunk_declined64(const SeD3D11MapChunks *t, uint64_t base, uint64_t end) {
    for (unsigned i = 0; i < t->declined_count; ++i)
        if (t->declined[i][0] == base && t->declined[i][1] == end) return 1;
    return 0;
}
/* Is `at` inside ANY declined piece? Answered WITHOUT reading /proc/self/maps, so a Map whose
 * slice lies in a piece that can never become a chunk costs no maps read at all. */
static int se_d3d11_chunk_declined_covers64(const SeD3D11MapChunks *t, uint64_t at) {
    if (!t->armed) return 0;
    for (unsigned i = 0; i < t->declined_count; ++i)
        if (at >= t->declined[i][0] && at < t->declined[i][1]) return 1;
    return 0;
}

/* Register a freshly published chunk. Returns 1 on success; 0 when the table is full (the caller
 * declines the piece and serves that Map by the per-slice law). */
static int se_d3d11_chunk_register64(SeD3D11MapChunks *t, uint64_t base, uint64_t end, void *anchor) {
    if (!t->armed || base >= end || end - base > SE_D3D11_MAP_CHUNK_PIECE) return 0;
    for (unsigned i = 0; i < t->count; ++i) /* d3dmap2: chunks never overlap (no grid, no extension) */
        if (base < t->chunks[i].end && t->chunks[i].base < end) { ++t->register_failures; return 0; }
    if (t->count >= SE_D3D11_MAP_CHUNKS_MAX) { ++t->register_failures; return 0; }
    t->chunks[t->count].base = base;
    t->chunks[t->count].end = end;
    t->chunks[t->count].anchor = anchor;
    ++t->count;
    ++t->publishes;
    fprintf(stderr, "d3d11_map_chunk base=0x%llx end=0x%llx size=%llu anchor=%p count=%u\n",
            (unsigned long long)base, (unsigned long long)end, (unsigned long long)(end - base), anchor, t->count);
    return 1;
}

/* Serve counter (the embedding bumps it on every turn-free chunk serve; the check asserts it). */
static inline __attribute__((always_inline)) void se_d3d11_chunk_served64(SeD3D11MapChunks *t) { ++t->serves; }
#endif
