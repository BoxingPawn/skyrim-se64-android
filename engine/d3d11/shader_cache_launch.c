#define _GNU_SOURCE
#include "../android/app/src/main/cpp/se64_shader_cache.h"

/* Optional HOST/ARM benchmark launcher. Select an owned stable cache directory
 * outside the per-run cwd; DXVK keeps its executable-name cache convention.
 * Never copies or merges cache files and never changes a preexisting config.
 */
int main(int argc, char **argv)
{
    Se64ShaderCache cache;
    if (argc < 4) {
        fprintf(stderr, "usage: shader_cache_launch CACHE_DIRECTORY auto|1..8 COMMAND [ARG...]\n");
        return 2;
    }
    if (mkdir(argv[1], 0700) && errno != EEXIST) { perror("cache directory"); return 2; }
    if (!getenv("DXVK_STATE_CACHE_PATH") && setenv("DXVK_STATE_CACHE_PATH", argv[1], 1)) return 2;
    if (se64_shader_cache_setup(argv[1], !strcmp(argv[2], "auto") ? NULL : argv[2], &cache)) {
        perror("shader cache setup"); return 2;
    }
    fprintf(stderr, "se64_shader_cache path=%s writable=%d compiler_threads=%u (0=auto)\n",
            cache.cache_path, cache.writable, cache.compiler_threads);
    execvp(argv[3], argv + 3);
    perror("shader cache command");
    return 2;
}
