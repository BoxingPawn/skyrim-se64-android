/* Win64 decimal strtod, shared growable scanner with atof64.h. RCX input,
 * RDX optional full64 end-pointer; private RAX=end convention retained.
 * No input-length cap; unsupported grammar/range/error profiles are explicit. */
#ifndef SE64_STRTOD64_H
#define SE64_STRTOD64_H
#include "atof64.h"
static inline int se_strtod_import64(SeCpu*c){return se_decimal_import64(c,1);}
#endif
