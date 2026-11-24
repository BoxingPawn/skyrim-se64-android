/* Opt-in checked lookup, sharing the existing validated managed-table binding.
 * Cache only indices in its existing 256-slot storage; no ABI/layout change.
 * The table owner must preserve disjoint nonwrapping regions, just as for the
 * original region index. Each candidate rereads count, bounds, backing and
 * permissions. Unbound/shared/observed/zero-length accesses keep the old scan.
 * Fine keys separate small allocations sharing a page; coarse keys cover
 * streaming accesses; four recent indices cover alternating large regions.
 */
#ifndef SE64_REGION_LOOKUP64_H
#define SE64_REGION_LOOKUP64_H
#ifdef SE64_REGION_LOOKUP_PROFILE64
typedef struct{uint64_t probes,hits[6],scans;}SeRegionLookupStats64;
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((weak,visibility("default"))) __thread SeRegionLookupStats64 se_region_lookup_stats64;
#ifdef __cplusplus
}
#endif
#define SE_REGION_LOOKUP_COUNT64(x) (++se_region_lookup_stats64.x)
#else
#define SE_REGION_LOOKUP_COUNT64(x) ((void)0)
#endif
static inline __attribute__((always_inline)) unsigned se_region_lookup_fine64(uint64_t a){
    return (unsigned)(((a>>4)*UINT64_C(0x9e3779b97f4a7c15))>>57);
}
static inline __attribute__((always_inline)) unsigned se_region_lookup_coarse64(uint64_t a){
    return 128+(unsigned)(((a>>12)*UINT64_C(0x9e3779b97f4a7c15))>>58);
}
static inline __attribute__((always_inline)) void se_region_lookup_record64(SeRegionIndex64*m,uint64_t a,size_t i){
    m->index[se_region_lookup_fine64(a)]=i;
    m->index[se_region_lookup_coarse64(a)]=i;
    if(m->index[192]!=i){
        m->index[195]=m->index[194];m->index[194]=m->index[193];
        m->index[193]=m->index[192];m->index[192]=i;
    }
}
static inline __attribute__((always_inline)) int se_region_lookup_contains64(const SeRegion*r,uint64_t a,size_t n,int w){
    return a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!w||r->writable);
}
static inline size_t se_region_lookup_probe64(SeRegionIndex64*m,SeCpu*c,uint64_t a,size_t n,int w,size_t count){
    /* The last recorded index normally equals the hint which just missed.
     * Try its alternate first; compute hashes lazily only when recent ranges
     * fail. Candidates still reread every live permission/bounds field. */
    SE_REGION_LOOKUP_COUNT64(probes);
#define SE_REGION_LOOKUP_TRY64(slot,k) do {size_t i=m->index[(slot)]; \
    if(i<count&&se_region_lookup_contains64(&c->regions[i],a,n,w)){ \
        SE_REGION_LOOKUP_COUNT64(hits[k]);se_region_lookup_record64(m,a,i);return i;} \
    }while(0)
    SE_REGION_LOOKUP_TRY64(193,0);
    SE_REGION_LOOKUP_TRY64(192,1);
    SE_REGION_LOOKUP_TRY64(194,2);
    SE_REGION_LOOKUP_TRY64(195,3);
    SE_REGION_LOOKUP_TRY64(se_region_lookup_fine64(a),4);
    SE_REGION_LOOKUP_TRY64(se_region_lookup_coarse64(a),5);
#undef SE_REGION_LOOKUP_TRY64
    SE_REGION_LOOKUP_COUNT64(scans);return SIZE_MAX;
}
#endif
