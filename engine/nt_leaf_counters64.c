/* Storage + dump for the NT leaf/itail diagnostic counters (see nt_leaf_counters64.h). */
#ifdef NT_LEAF_COUNTERS
#include "nt_leaf_counters64.h"
#include <stdio.h>
#include <stdlib.h>
uint64_t nt_cnt_leaf_new_calls64, nt_cnt_leaf_old_calls64, nt_cnt_leaf_new_tails64,
    nt_cnt_leaf_old_tails64, nt_cnt_itail_fast64, nt_cnt_itail_dispatch64, nt_cnt_rows64;
__attribute__((destructor)) static void nt_leaf_counters_dump64(void)
{
    const char *p = getenv("NT_LEAF_COUNT_FILE");
    if (!p) return;
    FILE *f = fopen(p, "a");
    if (!f) return;
    fprintf(f, "leaf_new_calls %llu\nleaf_old_calls %llu\nleaf_new_tails %llu\nleaf_old_tails %llu\n"
               "itail_fast %llu\nitail_dispatch %llu\n",
            (unsigned long long)nt_cnt_leaf_new_calls64, (unsigned long long)nt_cnt_leaf_old_calls64,
            (unsigned long long)nt_cnt_leaf_new_tails64, (unsigned long long)nt_cnt_leaf_old_tails64,
            (unsigned long long)nt_cnt_itail_fast64, (unsigned long long)nt_cnt_itail_dispatch64);
    fclose(f);
}
#endif
