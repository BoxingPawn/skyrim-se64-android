/* nt_import_tso64.h — x86-TSO bracket for DIRECT import rows with plain guest accesses
 * (R21 se64-glm-tsoimp1 step 3; see tso/OPTIONS.md §6 and the corrected statement there).
 *
 * FACTS (agent result table direct_rows_tso.tsv, c10 pipeline): the generated row bodies of
 * 12 DIRECT rows move guest bytes with PLAIN loads/stores (libc memcpy/memmove/memset/memchr/
 * memcmp/str* passes and byte-loop stores over se_ptr pointers) while the NT caller maps its
 * guest accesses LDAPR/STLR (--tso ldapr-stlr). The direct call site (native_tier64.py
 * _imp_tail64/_import_chain: imp = se64_nt_import64(i); rc = imp(C)) adds NO barrier, and the
 * tier-2 route's turn enter/leave is a no-op while the turn is lazily held. The exhaustive
 * model check (tso/tso_imp_model64.c) shows the resulting x86-TSO divergence is the STORE
 * side: NT STLR -> row plain STR (and row plain STR -> next row plain STR) may become visible
 * in the other order, an outcome x86 forbids.
 *
 * MINIMAL bracket per row class (emitted around the WHOLE row wrapper - tf branch, time/perf
 * duty and case body alike - by nt_import_fns64.py --tso-bracket, default OFF = the driver
 * text stays byte-identical):
 *   rows whose bodies plain-STORE guest bytes : dmb ishst BEFORE the row + dmb ishld after.
 *     ishst before orders every prior store of this thread (incl. the caller's NT STLRs and
 *     the previous row's plain stores) before the row's plain stores: closes the model's
 *     litmus A and B. The row's plain loads need no pre-barrier (a prior NT LDAPR acquire
 *     already orders later accesses; StoreLoad stays free in TSO).
 *   rows whose bodies only plain-LOAD guest bytes: dmb ishld AFTER the row only. On
 *     other-MCA cores the plain-load compositions cannot diverge from x86 even unbracketed
 *     (model litmus C = a legal x86 race); the barrier is insurance for the architectural
 *     non-MCA corner (OPTIONS.md §0) and orders the row's loads before this thread's next
 *     loads/stores (load->store pairs into a following plain row included).
 *   ishld after BOTH classes additionally orders the row's plain loads before all subsequent
 *     accesses; every following NT store is an STLR (release: prior accesses ordered) and a
 *   following row re-brackets itself.
 * Rows whose guest accesses go only through se_load/se_store (SE_GUEST_*_ORDER: SEQ_CST, or
 * ACQUIRE/RELEASE with SE64_TSO_RCPC64 - LDAPR/STLR, exactly TSO), kernel-serviced bytes
 * (read/mmap/mprotect) or no guest bytes at all need NO bracket: their ordering is already
 * at or above the NT mapping.
 *
 * HOST x86 builds: x86 is TSO natively; the brackets compile to nothing (the driver text and
 * behavior are unchanged there). ARM64: exactly one DMB per side, inner-shareable (all
 * threads of this process).
 */
#ifndef SE64_NT_IMPORT_TSO64_H
#define SE64_NT_IMPORT_TSO64_H
#if defined(__aarch64__)
#define se64_import_tso_pre64()  __asm__ __volatile__("dmb ishst" ::: "memory")
#define se64_import_tso_post64() __asm__ __volatile__("dmb ishld" ::: "memory")
#else
/* x86-TSO host (oracle/validation builds): no barrier needed, keep the compiler edge. */
#define se64_import_tso_pre64()  __asm__ __volatile__("" ::: "memory")
#define se64_import_tso_post64() __asm__ __volatile__("" ::: "memory")
#endif
#endif
