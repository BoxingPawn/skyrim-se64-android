/* Minimal fn_replay64 candidate (20 lines): forwards every lookup to the
 * Tier-0 body bundle to prove the dlopen + se64_nt_lookup64 + int f(SeCpu*)
 * plumbing. The bundle comes from SE64_BODY_BUNDLE in this same process. */
#include "runtime.h"
#include "body_bundle64.h"

typedef int (*SeFnBody64)(SeCpu *);

SeFnBody64 se64_nt_lookup64(uint64_t entry) {
    static SeBodyBundleHandle64 h;
    if (se_body_bundle_load64(&h)) return 0;
    const SeBodyBundleRecord64 *r = h.find(entry);
    return r ? r->entry : 0;
}
