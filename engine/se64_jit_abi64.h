/* Clean-room runtime ABI & lazy loader for optional on-device JIT (libse64jit.so).
 *
 * Zero copyrighted game bytes. When libse64jit.so is absent (Expert AOT APK),
 * every helper below is a fast no-op and behavior is byte-identical to AOT.
 */
#ifndef SE64_JIT_ABI64_H
#define SE64_JIT_ABI64_H
#include "runtime.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*SeJitInitFn64)(uint64_t image_base, const uint8_t *image_bytes, size_t image_size,
                             const char *cache_dir);
typedef int (*SeJitAddImageFn64)(uint64_t image_base, const uint8_t *image_bytes, size_t image_size,
                                 uint32_t exc_rva, uint32_t exc_size);
typedef void (*SeJitSetPrefixStopFn64)(uint64_t stop_pc);
typedef int (*SeJitCallFn64)(SeCpu *c, uint64_t target);

typedef struct {
    void *lib;
    int probed; /* 0 = untouched, 1 = loaded & valid, -1 = absent/invalid */
    SeJitInitFn64 init;
    SeJitAddImageFn64 add_image;
    SeJitSetPrefixStopFn64 set_prefix_stop;
    SeJitCallFn64 call_prefix;
    SeJitCallFn64 call;
} SeJitHandle64;

static inline const char *se64_jit_lib_name64(void) {
    const char *env = getenv("SE64_JIT_LIB");
    return (env && *env) ? env : "libse64jit.so";
}

static inline int se64_jit_load64(SeJitHandle64 *h) {
    if (!h) return -1;
    int st = __atomic_load_n(&h->probed, __ATOMIC_ACQUIRE);
    if (st != 0) return st == 1 ? 0 : -1;
    const char *path = se64_jit_lib_name64();
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        __atomic_store_n(&h->probed, -1, __ATOMIC_RELEASE);
        return -1;
    }
    void *s_init = dlsym(lib, "se64_jit_init64");
    void *s_add = dlsym(lib, "se64_jit_add_image64");
    void *s_stop = dlsym(lib, "se64_jit_set_prefix_stop64");
    void *s_prefix = dlsym(lib, "se64_jit_call_prefix64");
    void *s_call = dlsym(lib, "se64_jit_call64");
    if (!s_init || !s_stop || !s_prefix || !s_call) {
        fprintf(stderr, "se64_jit_load64 symbol_missing path=%s init=%d stop=%d prefix=%d call=%d\n",
                path, !!s_init, !!s_stop, !!s_prefix, !!s_call);
        dlclose(lib);
        __atomic_store_n(&h->probed, -1, __ATOMIC_RELEASE);
        return -1;
    }
    h->lib = lib;
    memcpy(&h->init, &s_init, sizeof(h->init));
    memcpy(&h->add_image, &s_add, sizeof(h->add_image));
    memcpy(&h->set_prefix_stop, &s_stop, sizeof(h->set_prefix_stop));
    memcpy(&h->call_prefix, &s_prefix, sizeof(h->call_prefix));
    memcpy(&h->call, &s_call, sizeof(h->call));
    __atomic_store_n(&h->probed, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "se64_jit_loaded64 path=%s\n", path);
    return 0;
}

static inline int se64_jit_available64(void) {
    const char *path = se64_jit_lib_name64();
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 0;
    int ok = dlsym(lib, "se64_jit_init64") && dlsym(lib, "se64_jit_call64")
          && dlsym(lib, "se64_jit_call_prefix64") && dlsym(lib, "se64_jit_set_prefix_stop64");
    dlclose(lib);
    return ok ? 1 : 0;
}

#ifdef __cplusplus
}
#endif
#endif
