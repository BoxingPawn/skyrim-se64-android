#define _GNU_SOURCE
#include "se64_diagnostics.h"

#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>
#include <unwind.h>
#include <zlib.h>
#include "se64_log_hygiene64.h"

#define TAG "se64-diag"
#define LOGI(...) ((void)__android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__))
#define LOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__))

static _Atomic uint64_t guest_rip, guest_steps, file_reads, frontier, presents;
static __thread _Atomic uint64_t thread_guest_rip;
static char diag_dir[768];
static char crash_path[896];
static int crash_fd = -1;
static unsigned png_every;
static pthread_once_t init_once = PTHREAD_ONCE_INIT;

static void write_all(int fd, const void *data, size_t size)
{
    const unsigned char *p = (const unsigned char *)data;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        p += (size_t)n;
        size -= (size_t)n;
    }
}

struct unwind_list { uintptr_t pc[48]; unsigned count; };
static _Unwind_Reason_Code unwind_cb(struct _Unwind_Context *ctx, void *arg)
{
    struct unwind_list *list = (struct unwind_list *)arg;
    uintptr_t pc = (uintptr_t)_Unwind_GetIP(ctx);
    if (pc && list->count < sizeof list->pc / sizeof list->pc[0])
        list->pc[list->count++] = pc;
    return list->count >= sizeof list->pc / sizeof list->pc[0]
        ? _URC_END_OF_STACK : _URC_NO_REASON;
}

static uintptr_t context_pc(void *raw)
{
    ucontext_t *uc = (ucontext_t *)raw;
#if defined(__aarch64__)
    return (uintptr_t)uc->uc_mcontext.pc;
#elif defined(__x86_64__)
    return (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
#else
    (void)uc;
    return 0;
#endif
}

static void crash_handler(int sig, siginfo_t *info, void *context)
{
    char line[256];
    int n;
    struct unwind_list trace = {{0}, 0};
    uint64_t rip = atomic_load_explicit(&thread_guest_rip, memory_order_relaxed);
    uintptr_t pc = context_pc(context);
    n = snprintf(line, sizeof line,
        "CRASH signal=%d fault=0x%llx guest_rip=0x%llx native_pc=0x%llx tid=%ld\n",
        sig, (unsigned long long)(uintptr_t)(info ? info->si_addr : NULL),
        (unsigned long long)rip, (unsigned long long)pc, (long)gettid());
    if (n > 0) {
        size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
        if (crash_fd >= 0) write_all(crash_fd, line, len);
        __android_log_write(ANDROID_LOG_FATAL, TAG, line);
    }
    /* Android's unwinder uses the captured signal stack and gives the root
     * operator useful native frames even when the guest PC is the key clue. */
    _Unwind_Backtrace(unwind_cb, &trace);
    for (unsigned i = 0; i < trace.count; ++i) {
        n = snprintf(line, sizeof line, "CRASH backtrace[%02u]=0x%llx\n", i,
                     (unsigned long long)trace.pc[i]);
        if (n > 0) {
            size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;
            if (crash_fd >= 0) write_all(crash_fd, line, len);
            __android_log_write(ANDROID_LOG_FATAL, TAG, line);
        }
    }
    if (crash_fd >= 0) fsync(crash_fd);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void *progress_thread(void *unused)
{
    unsigned long long session_bytes = 0;
    (void)unused;
    for (;;) {
        struct timespec delay = {5, 0};
        nanosleep(&delay, NULL);
        uint64_t p = atomic_load_explicit(&presents, memory_order_relaxed);
        uint64_t rip = atomic_load_explicit(&guest_rip, memory_order_relaxed);
        uint64_t steps = atomic_load_explicit(&guest_steps, memory_order_relaxed);
        uint64_t reads = atomic_load_explicit(&file_reads, memory_order_relaxed);
        uint64_t edge = atomic_load_explicit(&frontier, memory_order_relaxed);
        char line[256];
        int n = snprintf(line, sizeof line,
            "progress presents=%llu guest_steps=%llu reads=%llu guest_rip=0x%llx frontier=0x%llx",
            (unsigned long long)p, (unsigned long long)steps,
            (unsigned long long)reads, (unsigned long long)rip,
            (unsigned long long)edge);
        if (n > 0) {
            LOGI("%s", line);
            if (crash_fd >= 0 && session_bytes < SE64_DIAG_RUN_LOG_MAX_BYTES) {
                write_all(crash_fd, line, (size_t)n);
                write_all(crash_fd, "\n", 1);
                session_bytes += (unsigned long long)n + 1ULL;
            }
        }
    }
    return NULL;
}

static uint32_t be32(uint32_t x)
{
    return ((x & 0xffu) << 24) | ((x & 0xff00u) << 8) |
           ((x >> 8) & 0xff00u) | ((x >> 24) & 0xffu);
}

static int png_chunk(int fd, const char type[4], const void *data, uint32_t len)
{
    uint32_t be_len = be32(len), crc;
    uLong crcval = crc32(0L, Z_NULL, 0);
    write_all(fd, &be_len, 4);
    write_all(fd, type, 4);
    if (len) write_all(fd, data, len);
    crcval = crc32(crcval, (const Bytef *)type, 4);
    if (len) crcval = crc32(crcval, (const Bytef *)data, len);
    crc = be32((uint32_t)crcval);
    write_all(fd, &crc, 4);
    return 0;
}

void se64_diag_capture_rgba(const void *pixels, unsigned width, unsigned height,
                            size_t row_pitch)
{
    uint64_t frame;
    size_t row_bytes, raw_size;
    unsigned char *raw = NULL, *compressed = NULL;
    uLongf compressed_size;
    char path[1024];
    int fd = -1;
    if (!pixels || !png_every || !width || !height || width > 8192 || height > 8192) return;
    row_bytes = (size_t)width * 4;
    if (row_pitch < row_bytes || height > (SIZE_MAX / (row_bytes + 1))) return;
    frame = atomic_load_explicit(&presents, memory_order_relaxed);
    if (!frame || frame % png_every) return;
    raw_size = (row_bytes + 1) * (size_t)height;
    raw = (unsigned char *)malloc(raw_size);
    if (!raw) goto done;
    for (unsigned y = 0; y < height; ++y) {
        raw[(row_bytes + 1) * y] = 0; /* PNG filter None */
        memcpy(raw + (row_bytes + 1) * y + 1,
               (const unsigned char *)pixels + (size_t)y * row_pitch, row_bytes);
    }
    compressed_size = compressBound((uLong)raw_size);
    compressed = (unsigned char *)malloc((size_t)compressed_size);
    if (!compressed || compress2(compressed, &compressed_size, raw, (uLong)raw_size, Z_BEST_SPEED) != Z_OK)
        goto done;
    snprintf(path, sizeof path, "%s/frame-%08llu.png", diag_dir, (unsigned long long)frame);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) goto done;
    static const unsigned char sig[8] = {137,80,78,71,13,10,26,10};
    write_all(fd, sig, sizeof sig);
    struct { uint32_t width, height; unsigned char depth, color, comp, filter, interlace; } ihdr = {
        be32(width), be32(height), 8, 6, 0, 0, 0
    };
    png_chunk(fd, "IHDR", &ihdr, 13);
    png_chunk(fd, "IDAT", compressed, (uint32_t)compressed_size);
    png_chunk(fd, "IEND", NULL, 0);
    fsync(fd);
    close(fd);
    fd = -1;
    LOGI("frame_png frame=%llu size=%ux%u path=%s", (unsigned long long)frame, width, height, path);
done:
    if (fd >= 0) close(fd);
    free(compressed);
    free(raw);
}

static void install_once(void)
{
    struct sigaction sa;
    const char *every = getenv("SE64_FRAME_PNG_EVERY");
    if (every && *every) {
        char *end = NULL;
        unsigned long n = strtoul(every, &end, 10);
        if (end != every && !*end && n <= 1000000) png_every = (unsigned)n;
    }
    snprintf(crash_path, sizeof crash_path, "%s/run.log", diag_dir);
    (void)se64_log_rotate_if_large64(crash_path, SE64_DIAG_RUN_LOG_MAX_BYTES);
    crash_fd = open(crash_path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    pthread_t thread;
    if (pthread_create(&thread, NULL, progress_thread, NULL) == 0)
        pthread_detach(thread);
    LOGI("diagnostics ready dir=%s frame_png_every=%u", diag_dir, png_every);
}

int se64_diag_init(const char *files_dir)
{
    if (!files_dir || !*files_dir) return -1;
    if (snprintf(diag_dir, sizeof diag_dir, "%s/diagnostics", files_dir) >= (int)sizeof diag_dir)
        return -1;
    if (mkdir(diag_dir, 0700) && errno != EEXIST) return -1;
    pthread_once(&init_once, install_once);
    return 0;
}

void se64_diag_guest_progress(uint64_t rip, uint64_t steps, uint64_t reads, uint64_t edge)
{
    atomic_store_explicit(&thread_guest_rip, rip, memory_order_relaxed);
    atomic_store_explicit(&guest_rip, rip, memory_order_relaxed);
    atomic_store_explicit(&guest_steps, steps, memory_order_relaxed);
    atomic_store_explicit(&file_reads, reads, memory_order_relaxed);
    atomic_store_explicit(&frontier, edge, memory_order_relaxed);
}

void se64_diag_presented(void)
{
    atomic_fetch_add_explicit(&presents, 1, memory_order_relaxed);
}
