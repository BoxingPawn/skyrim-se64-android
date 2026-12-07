/* SE64 Android M3 shell entry point.
 *
 * SDLActivity loads libSDL2.so + libmain.so (getLibraries()) and calls SDL_main
 * on the dedicated SDL thread once the ANativeWindow-backed SDLSurface exists.
 * In the Android driver build SDL_main waits for Java to wire app paths and
 * then starts the real generated driver on a large-stack pthread. The default
 * shell build retains its native-window present path and diagnostics.
 */
#include <SDL.h>
#include <SDL_syswm.h>

#include <android/log.h>
#include <jni.h>

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/mman.h>
#include "input/xinput_shm64.h"
#include "../../../../../d3d11/frame_shm.h"
#include "se64_frame_bitmap64.h"
#include "se64_diagnostics.h"
#include "se64_env_override.h"
#include "se64_prefs_profile.h"
#include "se64_papyrus_profile.h"
#include "se64_capture_profile.h"
#include "se64_shader_cache.h"
#include "se64_log_hygiene64.h"
#include "se64_process_limits.h"
#if defined(SE64_ANDROID_EXEC_DRIVER)
/* R21 present1: AHB present path (inert unless the profile sets
 * SE64_PRESENT_AHB=1; the driver then falls in at runtime). */
#include "se64_present_ahb.h"
#include "../../../../../android_perf64.h"
#include "../../../../../se64_perf_ctl64.h"
#endif

#if defined(SE64_ANDROID_DRIVER)
/* Linked-driver profile: the staged driver main is renamed and linked here. */
int se64_driver_main(int argc, char **argv);
#else
#include "se64_present_sw.h"
#if defined(SE64_ANDROID_DXVK)
#include "se64_present_dxvk.h"
#endif
#endif

#define LOGI(...) ((void)__android_log_print(ANDROID_LOG_INFO, "se64", __VA_ARGS__))
#define LOGW(...) ((void)__android_log_print(ANDROID_LOG_WARN, "se64", __VA_ARGS__))
#define LOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, "se64", __VA_ARGS__))

static char se64_data_dir[512];
static char se64_saves_dir[512];
static char se64_profile_dir[512];
static char se64_files_dir[512];
static char se64_private_dir[512];
static SeXInputShm64 *se64_input_shared;
#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
static SDL_Window *se64_shell_window; /* parent input surface; AHB parent */
#endif

#if defined(SE64_ANDROID_EXEC_DRIVER)
/* R21 present3: the ANativeWindow identity SDL currently publishes for the
 * shell window (NULL before the first surfaceChanged, NULL again after every
 * surface destroy, a NEW pointer after recreation). */
static void *se64_sdl_native_window(void)
{
    SDL_SysWMinfo wm;
    memset(&wm, 0, sizeof wm);
    SDL_VERSION(&wm.version);
    if (!se64_shell_window || !SDL_GetWindowWMInfo(se64_shell_window, &wm))
        return NULL;
    /* SDL_SYSWM_ANDROID is an ENUM MEMBER of SDL_syswm.h, not a macro:
     * #if defined(SDL_SYSWM_ANDROID) is always false (present2's one-shot
     * read compiled to a constant NULL here - the second reason the P2 arm
     * logged "no ANativeWindow" besides the env-order bug). The platform
     * macro that actually gates the android union member is
     * SDL_VIDEO_DRIVER_ANDROID (SDL_config.h). */
#if defined(SDL_VIDEO_DRIVER_ANDROID)
    if (wm.subsystem == SDL_SYSWM_ANDROID)
        return wm.info.android.window;
#endif
    return NULL;
}
#endif

#include "se64_player_input.h"
#include "se64_app_lifecycle.h"
static long long se64_import_bytes;
static unsigned se64_import_copied, se64_import_verified, se64_import_failed;
typedef struct {
    int fd;
    void *mapping;
    size_t mapping_size;
    Se64FrameShmHeader *header;
    uint8_t *rgba;
} Se64FrameReader;

JNIEXPORT jlong JNICALL
Java_com_plum_se64_Se64FrameView_nativeOpenFrameShm(JNIEnv *env, jclass cls, jstring path_value)
{
    const char *path;
    struct stat st;
    Se64FrameReader *r;
    (void)cls;
    if (!path_value) return 0;
    path = (*env)->GetStringUTFChars(env, path_value, NULL);
    if (!path) return 0;
    r = (Se64FrameReader *)calloc(1, sizeof(*r));
    if (!r) { (*env)->ReleaseStringUTFChars(env,path_value,path); return 0; }
    r->fd = open(path, O_RDONLY | O_CLOEXEC);
    (*env)->ReleaseStringUTFChars(env,path_value,path);
    if (r->fd < 0 || fstat(r->fd,&st) != 0 || st.st_size < SE64_FRAME_SHM_HEADER_BYTES) goto fail;
    r->mapping_size=(size_t)st.st_size;
    r->mapping=mmap(NULL,r->mapping_size,PROT_READ,MAP_SHARED,r->fd,0);
    if (r->mapping==MAP_FAILED) { r->mapping=NULL; goto fail; }
    r->header=(Se64FrameShmHeader *)r->mapping;
    if (!se64_frame_shm_valid(r->header,r->mapping_size) || r->header->frame_bytes > (UINT64_C(64)<<20)) goto fail;
    r->rgba=(uint8_t *)malloc((size_t)r->header->frame_bytes);
    if (!r->rgba) goto fail;
    return (jlong)(intptr_t)r;
fail:
    if (r->mapping) munmap(r->mapping,r->mapping_size);
    if (r->fd>=0) close(r->fd);
    free(r);
    return 0;
}

JNIEXPORT jint JNICALL
Java_com_plum_se64_Se64FrameView_nativeFrameWidth(JNIEnv *env, jclass cls, jlong handle)
{ (void)env;(void)cls;Se64FrameReader*r=(Se64FrameReader *)(intptr_t)handle;return r&&r->header?(jint)r->header->width:0; }
JNIEXPORT jint JNICALL
Java_com_plum_se64_Se64FrameView_nativeFrameHeight(JNIEnv *env, jclass cls, jlong handle)
{ (void)env;(void)cls;Se64FrameReader*r=(Se64FrameReader *)(intptr_t)handle;return r&&r->header?(jint)r->header->height:0; }

JNIEXPORT jlong JNICALL
Java_com_plum_se64_Se64FrameView_nativeCopyFrame(JNIEnv *env, jclass cls, jlong handle, jobject target)
{
    Se64FrameReader*r=(Se64FrameReader *)(intptr_t)handle;
    uint8_t*dst=(uint8_t *)(*env)->GetDirectBufferAddress(env,target);
    jlong cap=(*env)->GetDirectBufferCapacity(env,target),frame=0;
    uint64_t frame_no=0;
    if(!r||!dst||cap<(jlong)r->header->frame_bytes||
       !se64_frame_shm_read(r->mapping,r->header,r->mapping_size,r->rgba,(size_t)r->header->frame_bytes,&frame_no))return -1;
    /* Ring pixels are RGBA8 and Bitmap.Config.ARGB_8888 is native
     * ANDROID_BITMAP_FORMAT_RGBA_8888: same byte order, no channel conversion.
     * se64_frame_bitmap64.h owns this contract (check_se64_frame_bitmap64.c);
     * the historical red/blue swap here swapped the colours of every frame-shm
     * screenshot (found 2026-11-14 against the correct AHB presenter). */
    se64_frame_bitmap_rgba8888(r->rgba,dst,(size_t)r->header->frame_bytes);
    frame=(jlong)frame_no;return frame;
}

JNIEXPORT void JNICALL
Java_com_plum_se64_Se64FrameView_nativeCloseFrameShm(JNIEnv *env, jclass cls, jlong handle)
{
    Se64FrameReader*r=(Se64FrameReader *)(intptr_t)handle;(void)env;(void)cls;
    if(!r)return;free(r->rgba);if(r->mapping)munmap(r->mapping,r->mapping_size);if(r->fd>=0)close(r->fd);free(r);
}
#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
#include "se64_exit_record64.h"
static char se64_native_lib_dir[512];
static char se64_image_path[576];
static char se64_input_path[576];
static char se64_output_path[576];
static volatile int se64_import_done;      /* set by Java after Data import (or existing manifest) */
static volatile int se64_runtime_ready;    /* set by Java once image+input paths are known */
static long long se64_driver_exit_code = -9900000000LL;

/* ---- unattended-run robustness ---------------------------------------- *
 * Long device runs must keep the driver alive across surface loss/recreation
 * (the child keeps publishing frames into the shared ring; the Java view
 * re-attaches on resume), and every driver exit must leave a clear logcat
 * line plus a bounded records file. The EXEC child is reaped by a dedicated
 * watchdog thread that does NOT depend on the SDL event loop, so a paused
 * or blocked SDL thread can never stop the pipe drain (the child would stall
 * on a full stdout pipe) or miss the exit status. */

static long long se64_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* Newest complete slot in the shared frame ring, read-only; 0 when the ring
 * is absent or still empty. Used only for diagnostics at driver exit. */
static unsigned long long se64_frame_last(const char *path)
{
    struct stat st;
    int fd;
    void *map;
    Se64FrameShmHeader *h;
    unsigned long long best = 0;
    unsigned i;
    if (!path || !path[0]) return 0;
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < (off_t)SE64_FRAME_SHM_HEADER_BYTES) {
        if (fd >= 0) close(fd);
        return 0;
    }
    map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return 0;
    h = (Se64FrameShmHeader *)map;
    if (se64_frame_shm_valid(h, (size_t)st.st_size)) {
        for (i = 0; i < SE64_FRAME_SHM_SLOTS; ++i) {
            Se64FrameShmSlot *s = se64_frame_shm_slot(map, h, i);
            if (!(__atomic_load_n(&s->sequence, __ATOMIC_ACQUIRE) & 1u)) {
                unsigned long long n = __atomic_load_n(&s->frame_no, __ATOMIC_RELAXED);
                if (n > best) best = n;
            }
        }
    }
    munmap(map, (size_t)st.st_size);
    return best;
}

/* Appends one key=value line to <files>/logs/driver-exit.txt and mirrors it to
 * logcat. Survives logcat wrap-around for unattended runs. */
static void se64_driver_write_exit_record(const char *reason, pid_t pid, int status,
                                          long long runtime_ms, unsigned long long last_frame)
{
    char path[640], line[320], text[160];
    struct timespec now;
    long long epoch = 0;
    int fd, n;
    if (clock_gettime(CLOCK_REALTIME, &now) == 0)
        epoch = (long long)now.tv_sec;
    n = se64_exit_record_line(line, sizeof line, epoch, pid, status, runtime_ms,
                              last_frame, reason);
    if (n < 0 || se64_exit_describe(status, text, sizeof text) < 0) {
        LOGE("driver exit record does not fit");
        return;
    }
    LOGI("driver exit record: %s (%s)", line, text);
    snprintf(path, sizeof path, "%s/logs/driver-exit.txt", se64_files_dir);
    (void)se64_log_rotate_if_large64(path, SE64_EXIT_RECORD_MAX_BYTES);
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) {
        LOGE("cannot open %s: %s", path, strerror(errno));
        return;
    }
    (void)fchmod(fd, 0644);
    if (write(fd, line, (size_t)n) != n || write(fd, "\n", 1) != 1)
        LOGE("driver exit record write failed: %s", strerror(errno));
    close(fd);
}

/* ---- Java notifications (com.plum.se64.Se64Activity statics) ----------- */

#include "se64_java_notify64.h"
static Se64JavaNotify64 se64_java_notifications;
static void se64_capture_java_vm(void)
{
    if (!se64_java_notifications.activity)
        LOGW("Java notifications unavailable: nativeSetPaths did not cache activity");
}
static void se64_notify_driver_started(void)
{
    if (se64_java_notify64(&se64_java_notifications,0,0,0,0,0,0))
        LOGW("driver start notification failed");
}
static void se64_notify_driver_exit(int kind,int code,int sig,
                                    long long runtime_ms,long long last_frame)
{
    if (se64_java_notify64(&se64_java_notifications,1,kind,code,sig,
                          (jlong)runtime_ms,(jlong)last_frame))
        LOGW("driver exit notification failed");
}

#endif

static void se64_diag_env(void)
{
    static const char *const names[] = {
        "SE64_DATA_DIR", "SE64_SAVES_DIR", "SE64_SHELL_FPS", "SE64_NATIVE_WINDOW",
        "SE64_DXVK", "SE64_BODY_ROOT", "SDL_AUDIODRIVER", "SE64_ANDROID_AUDIO",
        "DXVK_STATE_CACHE_PATH", "DXVK_STATE_CACHE", "DXVK_CONFIG_FILE", "DXVK_LOG_PATH", "SE64_DXVK_COMPILER_THREADS",
        "SE64_DISPLAY_HZ", "SE64_PRESENT_FPS_CAP", "SE64_PRESENT_MIN_INTERVAL_MS",
        "SE64_PRESENT_AHB", "SE64_PRESENT_AHB_PREROT", "SE64_PRESENT_AHB_STRETCH", "SE64_PRESENT_AHB_ASYNC_FENCE",
        "SE64_PRESENT_AHB_FSR", "SE64_PRESENT_AHB_FSR_SHARP", "SE64_PRESENT_AHB_OUT_SIZE", "SE64_RENDER_RES",
        "SE64_DXVK_FLUSH_US", "SE64_DXVK_CACHED_DYN", "SE64_ENGFIXES", "SE64_MNFIX", "SE64_CTDFIXES", "SE64_BRLOCK_OFF",
        "SE64_SYNC_FAST", "SE64_ROUTE_FAST", "SE64_JOB_BACKOFF_US",
        "SE64_D3D11_FAST_ADOPT", "SE64_NT_PRELOAD", "SE64_EARLY_BANDS_FIRST", "SE64_FAST_READFILE",
        "SE64_MODS_DIR", "SE64_COOP_IPC_SOCKET", "SE64_COOP_ACTIVE_ACTORS",
        "SE64_COLOR_GRADE", "SE64_THERMAL_STEPDOWN", "SE64_PERF_ADPF", "SE64_PERF_AFFINITY", "SE64_VFS_NEG_CACHE",
    };
    unsigned i;
    char text[1536];
    int at = snprintf(text, sizeof text, "pid=%d cpus=%d env[", (int)getpid(), SDL_GetCPUCount());
    for (i = 0; i < sizeof names / sizeof names[0] && at < (int)sizeof text - 8; ++i) {
        const char *v = getenv(names[i]);
        if (v)
            at += snprintf(text + at, (size_t)((int)sizeof text - at), "%s%s=%s",
                           at > 0 && text[at - 1] != '[' ? " " : "", names[i], v);
    }
    if (at < (int)sizeof text - 2)
        at += snprintf(text + at, (size_t)((int)sizeof text - at), "]");
    LOGI("%s", text);
}

/* ---- Java bridge (Se64Activity) -------------------------------------- */

static void copy_jstring(char *dst, size_t cap, JNIEnv *env, jstring value)
{
    const char *s = value ? (*env)->GetStringUTFChars(env, value, NULL) : NULL;
    if (s && *s) {
        snprintf(dst, cap, "%s", s);
    } else {
        dst[0] = 0;
    }
    if (s)
        (*env)->ReleaseStringUTFChars(env, value, s);
}

JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeSetPaths(JNIEnv *env, jclass cls,
                                               jstring data_dir, jstring saves_dir, jstring files_dir, jstring profile_dir,
                                               jstring private_dir)
{
#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
    if (se64_java_notify_init64(&se64_java_notifications,env,cls)) {
        LOGE("cannot cache activity notifications");
        return;
    }
#endif
    (void)cls;
    copy_jstring(se64_data_dir, sizeof se64_data_dir, env, data_dir);
    copy_jstring(se64_saves_dir, sizeof se64_saves_dir, env, saves_dir);
    copy_jstring(se64_files_dir, sizeof se64_files_dir, env, files_dir);
    copy_jstring(se64_profile_dir, sizeof se64_profile_dir, env, profile_dir);
    /* True app-private storage (getFilesDir()); se64_files_dir is the OBB run
     * dir (the game's cwd). The live control file polls the private path first
     * (docs/SE64-LIVECTL.md): FUSE obb ownership games do not apply there. */
    copy_jstring(se64_private_dir, sizeof se64_private_dir, env, private_dir);
    {
        char frame_path[640];
        snprintf(frame_path,sizeof frame_path,"%s/frame-shm.bin",se64_files_dir);
        if(unlink(frame_path)!=0&&errno!=ENOENT)
            LOGW("cannot remove stale frame ring %s: %s",frame_path,strerror(errno));
    }
    {
        char input_path[640];
        snprintf(input_path, sizeof input_path, "%s/input-state.bin", se64_files_dir);
        int fd = open(input_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0 && ftruncate(fd, (off_t)sizeof(SeXInputShm64)) == 0) {
            void *mapped = mmap(NULL, sizeof(SeXInputShm64), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (mapped != MAP_FAILED) {
                se64_input_shared = (SeXInputShm64 *)mapped;
                memset(se64_input_shared, 0, sizeof(*se64_input_shared));
                atomic_init(&se64_input_shared->sequence, 0);
                atomic_init(&se64_input_shared->packet_number, 0);
                se64_input_shared->magic = SE_XINPUT_SHM_MAGIC;
                se64_input_shared->version = SE_XINPUT_SHM_VERSION;
            }
        }
        if (fd >= 0) close(fd);
        if (!se64_input_shared) LOGE("input bridge unavailable: %s (%s)", input_path, strerror(errno));
        if (se64_player_open(input_path)) LOGE("physical input companion unavailable: %s", strerror(errno));
    }
    if(se64_app_open(se64_files_dir))LOGE("lifecycle companion unavailable: %s",strerror(errno));
    setenv("SE64_DATA_DIR", se64_data_dir, 1);
    setenv("SE64_SAVES_DIR", se64_saves_dir, 1);
    setenv("SE64_FILES_DIR", se64_files_dir, 1);
    LOGI("paths: data='%s' saves='%s' files='%s'", se64_data_dir, se64_saves_dir, se64_files_dir);
    if (se64_diag_init(se64_files_dir) != 0)
        LOGE("diagnostics initialization failed for '%s'", se64_files_dir);
}

static int se64_display_rot_plus1;

JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeSetDisplayRotation(JNIEnv *env, jclass cls, jint rotation)
{
    int encoded = (rotation >= 0 && rotation <= 3) ? ((int)rotation + 1) : 0;
    (void)env; (void)cls;
    __atomic_store_n(&se64_display_rot_plus1, encoded, __ATOMIC_RELEASE);
#if defined(SE64_ANDROID_EXEC_DRIVER)
    se64_present_ahb_set_display_rotation((int)rotation);
#endif
}

#if defined(SE64_ANDROID_EXEC_DRIVER)
/* Fallback for standalone libmain.so builds paired with an older classes.dex
 * that does not yet call nativeSetDisplayRotation(): query Activity.getDisplay().getRotation()
 * via SDL's JNI handle (API 30+; minSdk is 33). Returns 0..3 or -1. */
static int se64_query_android_display_rotation(void)
{
    JNIEnv *env = (JNIEnv *)SDL_AndroidGetJNIEnv();
    jobject activity;
    jclass act_cls, disp_cls;
    jmethodID get_disp, get_rot;
    jobject disp;
    jint rot = -1;
    if (!env) return -1;
    activity = (jobject)SDL_AndroidGetActivity();
    if (!activity) return -1;
    act_cls = (*env)->GetObjectClass(env, activity);
    if (act_cls) {
        get_disp = (*env)->GetMethodID(env, act_cls, "getDisplay", "()Landroid/view/Display;");
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); get_disp = NULL; }
        if (get_disp) {
            disp = (*env)->CallObjectMethod(env, activity, get_disp);
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); disp = NULL; }
            if (disp) {
                disp_cls = (*env)->GetObjectClass(env, disp);
                if (disp_cls) {
                    get_rot = (*env)->GetMethodID(env, disp_cls, "getRotation", "()I");
                    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); get_rot = NULL; }
                    if (get_rot) {
                        rot = (*env)->CallIntMethod(env, disp, get_rot);
                        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); rot = -1; }
                    }
                    (*env)->DeleteLocalRef(env, disp_cls);
                }
                (*env)->DeleteLocalRef(env, disp);
            }
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }
    (*env)->DeleteLocalRef(env, activity);
    return (rot >= 0 && rot <= 3) ? (int)rot : -1;
}
#endif

JNIEXPORT void JNICALL
Java_org_libsdl_app_SDLActivity_nativePublishXInput(JNIEnv *env, jclass cls,
                                                    jbyteArray gamepad, jint cursor_x,
                                                    jint cursor_y, jint mouse_buttons)
{
    (void)cls;
    if (!se64_input_shared || !gamepad || (*env)->GetArrayLength(env, gamepad) != 12) return;
    jbyte bytes[12];
    (*env)->GetByteArrayRegion(env, gamepad, 0, 12, bytes);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); return; }
    se64_player_publish_touch((const uint8_t*)bytes,cursor_x,cursor_y,(uint32_t)mouse_buttons);
}

JNIEXPORT void JNICALL
Java_org_libsdl_app_SDLActivity_nativeSetPlayerInputFocus(JNIEnv *env,jclass cls,jboolean focus){(void)env;(void)cls;se64_player_set_focus(focus);}
JNIEXPORT void JNICALL
Java_org_libsdl_app_SDLActivity_nativeSetTouchEnabled(JNIEnv *env,jclass cls,jboolean enabled){
 (void)env;(void)cls;pthread_mutex_lock(&se64_player_lock);se64_touch_enabled=!!enabled;
 if(!enabled)memset(&se64_touch_state,0,sizeof se64_touch_state);se64_player_publish_locked();pthread_mutex_unlock(&se64_player_lock);
}

JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeImportFinished(JNIEnv *env, jclass cls,
                                                     jint copied, jint verified, jint failed,
                                                     jlong bytes, jlong ms)
{
    (void)env; (void)cls;
    se64_import_copied = (unsigned)copied;
    se64_import_verified = (unsigned)verified;
    se64_import_failed = (unsigned)failed;
    se64_import_bytes = (long long)bytes;
#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
    se64_import_done = 1;
#endif
    LOGI("import finished: copied=%u verified=%u failed=%u bytes=%lld ms=%lld (data dir '%s')",
         se64_import_copied, se64_import_verified, se64_import_failed, se64_import_bytes,
         (long long)ms, se64_data_dir);
}

#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
/* Driver runtime wiring from Java: nativeLibraryDir (body bundle + packaged
 * .so dependencies) and the app-storage image/input/output paths. */
JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeSetRuntime(JNIEnv *env, jclass cls,
                                                 jstring native_lib_dir, jstring image_path,
                                                 jstring input_path, jstring output_path)
{
    (void)cls;
    copy_jstring(se64_native_lib_dir, sizeof se64_native_lib_dir, env, native_lib_dir);
    copy_jstring(se64_image_path, sizeof se64_image_path, env, image_path);
    copy_jstring(se64_input_path, sizeof se64_input_path, env, input_path);
    copy_jstring(se64_output_path, sizeof se64_output_path, env, output_path);
    if (se64_image_path[0] && se64_input_path[0])
        se64_runtime_ready = 1;
    LOGI("runtime: native_lib_dir='%s' image='%s' input='%s' output='%s'",
         se64_native_lib_dir, se64_image_path, se64_input_path, se64_output_path);
}
#endif

/* ---- Shell main ------------------------------------------------------- */

#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)

/* Driver bootstrap: reproduce the sanctioned device-run.sh profile against
 * app storage instead of a runner directory, then hand over to the driver. */
static void se64_driver_setenv_profile(const char *name, const char *value)
{
    if (setenv(name, value, 1) != 0)
        LOGE("setenv %s failed: %s", name, strerror(errno));
}

static int se64_env_override_set(void *ctx, const char *key, const char *value)
{
    (void)ctx;
    return setenv(key, value, 1);
}

static void se64_env_override_log(void *ctx, const char *line, const char *status)
{
    (void)ctx;
    LOGI("se64.env %s: %s", status, line);
}

static int se64_env_overrides_applied;
static void se64_driver_apply_env_overrides(void)
{
    char path[640];
    int n = snprintf(path, sizeof path, "%s/se64.env", se64_files_dir);
    FILE *probe;
    if (n < 0 || (size_t)n >= sizeof path) {
        LOGE("se64.env path too long");
        return;
    }
    /* R21 present3: the profile must be in the environment BEFORE
     * se64_present_ahb_prepare() runs in SDL_main (the AHB path gates on
     * SE64_PRESENT_AHB and must export its socket fd before the driver fork,
     * which happens minutes before the old call site inside
     * se64_driver_run). Applying it once here is idempotent: the later call
     * in se64_driver_run becomes a no-op once the file was seen. */
    if (se64_env_overrides_applied)
        return;
    probe = fopen(path, "r");
    if (!probe)
        return; /* not seen yet: keep the later call site authoritative */
    fclose(probe);
    se64_env_overrides_applied = 1;
    (void)se64_env_override_file(path, se64_env_override_set, se64_env_override_log, NULL);
}

#include "se64_run_defaults64.h"

static void se64_run_defaults_log(const char *line)
{
    LOGI("%s", line);
}

static void se64_driver_prepare_dirs(void)
{
    static const char *const dirs[] = {
        "Game", "WritableData", "LocalAppData", "Documents", "captures", "logs",
    };
    unsigned i;
    char link_target[640], link_path[256];
    struct stat link_stat;
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        char path[300];
        snprintf(path, sizeof path, "%s/%s", se64_files_dir, dirs[i]);
        if (mkdir(path, 0700) && errno != EEXIST)
            LOGW("mkdir %s failed: %s", path, strerror(errno));
    }
    /* ./Game/Data must point at the imported read-only Data tree. */
    snprintf(link_path, sizeof link_path, "%s/Game/Data", se64_files_dir);
    if (!se64_data_dir[0]) {
        LOGW("no data dir wired; leaving Game/Data as a plain directory");
    } else if (lstat(link_path, &link_stat) != 0 && errno == ENOENT) {
        snprintf(link_target, sizeof link_target, "%s", se64_data_dir);
        if (symlink(link_target, link_path))
            LOGW("symlink Game/Data -> %s failed: %s", link_target, strerror(errno));
        else
            LOGI("Game/Data -> %s", link_target);
    } else {
        LOGI("Game/Data already exists (kept)");
    }
}

#include "se64_bak_prune64.h"

#include "se64_rendiag_clean64.h"

static void se64_rdclean_warn(const char *name, int err)
{
    LOGW("rendiag cleanup %s: %s", name, strerror(err));
}

/* Detached: a 17k-file capture tree on FUSE storage can take seconds; the driver
 * never writes rendiag-* trees while se64.rendiag is absent, so no race. */
typedef struct { char run_dir[512]; char private_dir[512]; } Se64RdcleanArgs;

static void se64_rdclean_one(const char *dir)
{
    se64_rdclean_stats64 s;
    if (!dir || !dir[0]) return;
    if (se64_rendiag_clean64(dir, &s, se64_rdclean_warn) == 0 && !s.skipped_armed && (s.dirs || s.errors))
        LOGI("rendiag cleanup (%s): removed dirs=%u files=%u bytes=%llu errors=%u",
             dir, s.dirs, s.files, s.bytes, s.errors);
}

static void *se64_rdclean_thread(void *arg)
{
    Se64RdcleanArgs *a = arg;
    se64_rdclean_one(a->run_dir);
    if (a->private_dir[0] && strcmp(a->private_dir, a->run_dir) != 0)
        se64_rdclean_one(a->private_dir);
    free(a);
    return NULL;
}

static void se64_rdclean_start(void)
{
    pthread_t t;
    pthread_attr_t at;
    Se64RdcleanArgs *a = calloc(1, sizeof *a);
    if (!a) { LOGW("rendiag cleanup: alloc failed"); return; }
    snprintf(a->run_dir, sizeof a->run_dir, "%s", se64_files_dir);
    snprintf(a->private_dir, sizeof a->private_dir, "%s", se64_private_dir);
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, se64_rdclean_thread, a) != 0) { LOGW("rendiag cleanup: thread start failed"); free(a); }
    pthread_attr_destroy(&at);
}

static void se64_bak_prune_log(const char *what, const char *name, int err)
{
    if (err) LOGW("backup prune %s %s failed: %s", what, name, strerror(err));
    else LOGI("backup prune: removed %s", name);
}

/* Reset only the transient prefix fixture. Post-prefix Documents and
 * LocalAppData map to the private profile via android_save_recipe64.py;
 * this function never visits or rotates that persistent profile. */
static int se64_driver_reset_run_state(void)
{
    static const char *const reset_dirs[] = { "Documents", "LocalAppData" };
    char path[640];
    struct timespec now;
    unsigned i;

    if (clock_gettime(CLOCK_REALTIME, &now) != 0) {
        LOGE("clock_gettime for run-state backup failed: %s", strerror(errno));
        return -1;
    }
    for (i = 0; i < sizeof reset_dirs / sizeof reset_dirs[0]; ++i) {
        struct stat st;
        char backup[720];
        unsigned suffix = 0;
        int n;
        snprintf(path, sizeof path, "%s/%s", se64_files_dir, reset_dirs[i]);
        if (lstat(path, &st) == 0) {
            do {
                n = suffix == 0
                    ? snprintf(backup, sizeof backup, "%s.bak-%lld%09ld", path,
                               (long long)now.tv_sec, now.tv_nsec)
                    : snprintf(backup, sizeof backup, "%s.bak-%lld%09ld-%u", path,
                               (long long)now.tv_sec, now.tv_nsec, suffix);
                if (n < 0 || (size_t)n >= sizeof backup) {
                    LOGE("backup path too long for %s", path);
                    return -1;
                }
                ++suffix;
            } while (lstat(backup, &st) == 0);
            if (errno != ENOENT || rename(path, backup) != 0) {
                LOGE("cannot preserve run directory %s as %s: %s", path, backup,
                     strerror(errno));
                return -1;
            }
            LOGI("preserved prior run directory %s -> %s", path, backup);
        } else if (errno != ENOENT) {
            LOGE("cannot inspect run directory %s: %s", path, strerror(errno));
            return -1;
        }
        if (mkdir(path, 0700) != 0) {
            LOGE("cannot create fresh run directory %s: %s", path, strerror(errno));
            return -1;
        }
    }
    /* Rotated fixture backups accumulate per launch: keep the newest few. */
    for (i = 0; i < sizeof reset_dirs / sizeof reset_dirs[0]; ++i)
        (void)se64_bak_prune64(se64_files_dir, reset_dirs[i], SE64_BAK_KEEP64,
                               se64_bak_prune_log);
    /* Leftover diagnostic frame-capture trees (only when capture is not armed). */
    se64_rdclean_start();
    snprintf(path, sizeof path, "%s/frame-shm.bin", se64_files_dir);
    if (unlink(path) != 0 && errno != ENOENT) {
        LOGE("cannot remove stale frame ring %s: %s", path, strerror(errno));
        return -1;
    }

    {
        DIR *dir;
        struct dirent *entry;
        dir = opendir(se64_files_dir);
        if (!dir) {
            LOGE("cannot scan run directory %s: %s", se64_files_dir, strerror(errno));
            return -1;
        }
        while ((entry = readdir(dir)) != NULL) {
            const char *name = entry->d_name;
            const char *digits;
            const char *p;
            size_t len = strlen(name);
            char frame_path[1024];
            if (strncmp(name, "se64-frame-", 11) != 0 || len < 16 ||
                strcmp(name + len - 4, ".png") != 0)
                continue;
            digits = name + 11;
            for (p = digits; p < name + len - 4 && *p >= '0' && *p <= '9'; ++p) { }
            if (p != name + len - 4 || p == digits)
                continue;
            snprintf(frame_path, sizeof frame_path, "%s/%s", se64_files_dir, name);
            if (unlink(frame_path) != 0 && errno != ENOENT) {
                LOGE("cannot remove stale frame %s: %s", frame_path, strerror(errno));
                closedir(dir);
                return -1;
            }
        }
        closedir(dir);
    }
    {
        /* Expert AOT driver embeds original_ccc[] and recreates Game/Skyrim.ccc with O_EXCL;
         * Lazy clean-room APK keeps the user's on-device Game/Skyrim.ccc untouched. */
        int keep_ccc = 0;
        if (se64_native_lib_dir[0]) {
            char jit_so[640], bundle_so[640];
            snprintf(jit_so, sizeof jit_so, "%s/libse64jit.so", se64_native_lib_dir);
            snprintf(bundle_so, sizeof bundle_so, "%s/libse64bodybundle.so", se64_native_lib_dir);
            if (access(jit_so, R_OK) == 0 && access(bundle_so, R_OK) != 0)
                keep_ccc = 1;
        }
        if (!keep_ccc) {
            snprintf(path, sizeof path, "%s/Game/Skyrim.ccc", se64_files_dir);
            if (unlink(path) != 0 && errno != ENOENT) {
                LOGE("cannot remove stale CCC %s: %s", path, strerror(errno));
                return -1;
            }
        }
    }
    snprintf(path, sizeof path, "%s/native.bin", se64_files_dir);
    if (unlink(path) != 0 && errno != ENOENT) {
        LOGE("cannot remove stale driver output %s: %s", path, strerror(errno));
        return -1;
    }
    LOGI("cleared stale frames, CCC and native output; reset transient prefix directories; persistent player profile kept");
    return 0;
}

static void se64_driver_redirect_stdio(void)
{
    char log_path[640];
    int fd;
    snprintf(log_path, sizeof log_path, "%s/logs/driver.log", se64_files_dir);
    fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        LOGW("cannot open %s: %s (driver stdio stays on the default)", log_path, strerror(errno));
        return;
    }
    (void)fchmod(fd, 0644);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2)
        close(fd);
}

#if defined(SE64_ANDROID_EXEC_DRIVER)
#define SE64_DRIVER_LOG_LINE_CAP 3800
#define SE64_DRIVER_TAIL_LINES 200
typedef struct Se64DriverCapture {
    int pipe_fd;
    int log_fd;
    int eof;
    int log_capped;
    unsigned long long log_bytes;
    unsigned long long line_count;
    size_t line_len;
    int line_truncated;
    char line[SE64_DRIVER_LOG_LINE_CAP];
    char tail[SE64_DRIVER_TAIL_LINES][SE64_DRIVER_LOG_LINE_CAP];
} Se64DriverCapture;

static void se64_driver_capture_emit_line(Se64DriverCapture *cap)
{
    unsigned long long number = ++cap->line_count;
    unsigned slot = (unsigned)((number - 1) % SE64_DRIVER_TAIL_LINES);
    size_t n = cap->line_len;
    if (cap->line_truncated) {
        n = sizeof cap->line - 16;
        memcpy(cap->line + n, " [line clipped]", 15);
    }
    cap->line[n] = '\0';
    memcpy(cap->tail[slot], cap->line, n + 1);
    if (number <= 2000 || (number > 2000 && number % 1000 == 0))
        __android_log_print(ANDROID_LOG_INFO, "se64drv", "[%llu] %s", number, cap->line);
    cap->line_len = 0;
    cap->line_truncated = 0;
}

static void se64_driver_capture_bytes(Se64DriverCapture *cap, const char *data, size_t size)
{
    size_t i;
    for (i = 0; i < size; ++i) {
        unsigned char ch = (unsigned char)data[i];
        if (ch == '\n') {
            if (cap->line_len && cap->line[cap->line_len - 1] == '\r')
                --cap->line_len;
            se64_driver_capture_emit_line(cap);
        } else if (cap->line_len + 1 < sizeof cap->line) {
            cap->line[cap->line_len++] = (char)ch;
        } else {
            cap->line_truncated = 1;
        }
    }
}

static void se64_driver_capture_drain(Se64DriverCapture *cap)
{
    char data[16384];
    for (;;) {
        ssize_t got = read(cap->pipe_fd, data, sizeof data);
        if (got > 0) {
            if (cap->log_fd >= 0) {
                int hit_cap = 0;
                int wrc = se64_driver_log_write_capped64(&cap->log_fd, &cap->log_bytes,
                                                         SE64_DRIVER_LOG_MAX_BYTES,
                                                         data, (size_t)got, &hit_cap);
                if (wrc < 0) {
                    LOGE("driver.log write failed: %s", strerror(errno));
                } else if (hit_cap && !cap->log_capped) {
                    cap->log_capped = 1;
                    LOGW("driver.log reached %llu-byte cap; continuing pipe drain without file writes",
                         (unsigned long long)SE64_DRIVER_LOG_MAX_BYTES);
                }
            }
            se64_driver_capture_bytes(cap, data, (size_t)got);
            continue;
        }
        if (got == 0) {
            cap->eof = 1;
            if (cap->line_len || cap->line_truncated)
                se64_driver_capture_emit_line(cap);
            close(cap->pipe_fd);
            cap->pipe_fd = -1;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            LOGE("driver output pipe read failed: %s", strerror(errno));
            cap->eof = 1;
            close(cap->pipe_fd);
            cap->pipe_fd = -1;
        }
        break;
    }
}

static void se64_driver_capture_log_tail(const Se64DriverCapture *cap)
{
    unsigned long long first, n;
    first = cap->line_count > SE64_DRIVER_TAIL_LINES
        ? cap->line_count - SE64_DRIVER_TAIL_LINES + 1 : 1;
    __android_log_print(ANDROID_LOG_INFO, "se64drv", "---- last %llu of %llu driver lines ----",
                        cap->line_count - first + 1, cap->line_count);
    for (n = first; n <= cap->line_count; ++n) {
        unsigned slot = (unsigned)((n - 1) % SE64_DRIVER_TAIL_LINES);
        __android_log_print(ANDROID_LOG_INFO, "se64drv", "[tail %llu] %s", n, cap->tail[slot]);
    }
}

/* ---- EXEC child watchdog ---------------------------------------------- *
 * Owns the ONLY waitpid of the driver child, the stdout pipe drain and the
 * exit logging. Runs on a raw pthread so an Android-paused/blocking SDL main
 * thread (surface loss, app in background) cannot stall the pipe drain or
 * delay the exit report; the driver child survives surface recreation by
 * design and only dies when the app itself is destroyed (kill_request from
 * SDL_QUIT). */
typedef struct {
    pid_t child;
    Se64DriverCapture capture;
    char frame_shm_path[640];
    long long started_ms;
    volatile int kill_request;
    volatile int done;
    int exit_kind;
    int exit_code;
    int exit_signal;
    long long runtime_ms;
    unsigned long long last_frame;
} Se64DriverWatch;

static Se64DriverWatch se64_watch = { .child = -1, .capture = { .pipe_fd = -1, .log_fd = -1 } };

static void *se64_driver_watchdog_thread(void *arg)
{
    Se64DriverWatch *w = (Se64DriverWatch *)arg;
    char text[160];
    int status = 0, killed = 0, hard_killed = 0, kill_polls = 0, reaped = 0;
    while (!reaped) {
        if (w->capture.pipe_fd >= 0)
            se64_driver_capture_drain(&w->capture);
        if (w->kill_request && w->child > 0) {
            if (!killed) {
                LOGW("app quitting: sending SIGTERM to driver child pid=%d", (int)w->child);
                kill(w->child, SIGTERM);
                killed = 1;
            } else if (!hard_killed && ++kill_polls >= 15) {
                LOGW("driver child pid=%d did not exit after SIGTERM; escalating to SIGKILL", (int)w->child);
                kill(w->child, SIGKILL);
                hard_killed = 1;
            }
        }
        {
            pid_t done = waitpid(w->child, &status, WNOHANG);
            if (done == w->child)
                reaped = 1;
            else if (done < 0 && errno == ECHILD)
                reaped = 1;
            else
                usleep(100000);
        }
    }
    /* Final drain: EOF follows child death promptly; bounded at ~3 s (~0.5 s on app quit). */
    {
        int i, max_drain = w->kill_request ? 5 : 30;
        for (i = 0; i < max_drain && w->capture.pipe_fd >= 0; ++i) {
            se64_driver_capture_drain(&w->capture);
            if (w->capture.eof)
                break;
            usleep(100000);
        }
    }
    if (w->capture.pipe_fd >= 0) {
        close(w->capture.pipe_fd);
        w->capture.pipe_fd = -1;
    }
    if (w->capture.log_fd >= 0) {
        (void)fsync(w->capture.log_fd);
        close(w->capture.log_fd);
        w->capture.log_fd = -1;
    }
    se64_driver_capture_log_tail(&w->capture);
    w->runtime_ms = se64_monotonic_ms() - w->started_ms;
    w->last_frame = se64_frame_last(w->frame_shm_path);
    w->exit_kind = se64_exit_describe(status, text, sizeof text);
    w->exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    w->exit_signal = WIFSIGNALED(status) ? WTERMSIG(status) : -1;
    se64_driver_exit_code = w->exit_code;
    __android_log_print(ANDROID_LOG_INFO, "se64drv",
                        "DRIVER EXIT pid=%d %s%s after %lld ms, %llu driver lines, last frame %llu",
                        (int)w->child, text,
                        w->kill_request ? " (app-quit SIGTERM)" : "",
                        w->runtime_ms, w->capture.line_count, w->last_frame);
    se64_driver_write_exit_record(w->kill_request ? "app-quit-kill" : "driver-self-exit",
                                  w->child, status, w->runtime_ms, w->last_frame);
    se64_notify_driver_exit(w->exit_kind, w->exit_code, w->exit_signal,
                           w->runtime_ms, (long long)w->last_frame);
    w->done = 1;
    return NULL;
}

/* Idempotent forced teardown callable from Se64DriverService.onTaskRemoved() or
 * Se64Activity.onDestroy() when the user swipes the app away from Recents. */
JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeRequestShutdown(JNIEnv *env, jclass cls)
{
    pid_t child;
    int i;
    (void)env; (void)cls;
    se64_watch.kill_request = 1;
    child = se64_watch.child;
    if (child > 0 && !se64_watch.done) {
        LOGW("nativeRequestShutdown: stopping driver child pid=%d", (int)child);
        kill(child, SIGTERM);
        for (i = 0; i < 10 && !se64_watch.done; ++i) {
            if (kill(child, 0) != 0 && errno == ESRCH)
                break;
            usleep(50000);
        }
        if (!se64_watch.done && kill(child, 0) == 0) {
            LOGW("nativeRequestShutdown: escalating driver child pid=%d to SIGKILL", (int)child);
            kill(child, SIGKILL);
        }
    }
    se64_present_ahb_stop();
}
#else
JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeRequestShutdown(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
}
#endif

#if defined(SE64_ANDROID_DRIVER)
static void *se64_driver_thread(void *arg)
{
    char *argv[4];
    long long started_ms = se64_monotonic_ms();
    (void)arg;
    argv[0] = (char *)"se64-arm-driver";
    argv[1] = se64_image_path;
    argv[2] = se64_input_path;
    argv[3] = se64_output_path;
    LOGI("driver main enter: image='%s' input='%s' output='%s'",
         argv[1], argv[2], argv[3]);
    se64_driver_exit_code = se64_driver_main(4, argv);
    LOGI("driver main returned %lld", se64_driver_exit_code);
    {
        long long runtime_ms = se64_monotonic_ms() - started_ms;
        int wait_status = (int)(((unsigned long long)se64_driver_exit_code & 0xffULL) << 8);
        se64_driver_write_exit_record("driver-self-exit", getpid(), wait_status,
                                      runtime_ms, 0);
        se64_notify_driver_exit(SE64_EXIT_NORMAL,
                                WEXITSTATUS(wait_status), -1, runtime_ms, 0);
    }
    return NULL;
}
#endif

static int se64_driver_run(void)
{
#if defined(SE64_ANDROID_DRIVER)
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_t *use_attr = NULL;
#else
    pid_t child = -1;
#if defined(SE64_ANDROID_EXEC_DRIVER)
    pthread_t watchdog;
    Uint32 ahb_window_poll_ms = 0;
    void *ahb_window_seen = NULL;
    char *driver_argv[5];
    char executable[640], input_shm[640], frame_shm[640], log_path[640];
    int pipes[2];
#endif
#endif
    Uint32 last_report = SDL_GetTicks();

    memset(&se64_watch, 0, sizeof se64_watch);
    se64_watch.child = -1;
    se64_watch.capture.pipe_fd = -1;
    se64_watch.capture.log_fd = -1;
    se64_driver_exit_code = -9900000000LL;
    if (chdir(se64_files_dir) != 0) {
        LOGE("chdir(%s) failed: %s", se64_files_dir, strerror(errno));
        return 1;
    }
    LOGI("cwd=%s", se64_files_dir);
    se64_driver_prepare_dirs();
    /* First start: provision the standard run-dir switch files (never overwrites; marker se64.defaults.v2). */
    (void)se64_run_defaults_provision(se64_files_dir, se64_run_defaults_log);
    if(!se64_input_shared||!se64_player_shared||!se64_app_shared){LOGE("required player input mappings unavailable");return 1;}
#if defined(SE64_ANDROID_DRIVER)
    se64_driver_redirect_stdio();
#endif

    /* device-run.sh profile (identical variables/values), page-aligned to the
     * packaged body bundle and headless DXVK present path. */
    se64_driver_setenv_profile("SE64_HEADLESS_WINDOW", "1");
    se64_driver_setenv_profile("SDL_VIDEODRIVER", "se64-no-video");
    se64_driver_setenv_profile("SDL_AUDIODRIVER", "dummy");
    se64_driver_setenv_profile("SE64_ANDROID_AUDIO", "aaudio");
    /* The child publishes every successful Present through a shared frame
     * ring; PNG capture remains opt-in for diagnostics. */
    se64_driver_setenv_profile("SE64_FRAME_PNG_EVERY", "0");
    se64_driver_setenv_profile("SE64_DRIVER_FAST", "1");
    se64_driver_setenv_profile("SE64_QUIET_D3D11", "1");
    se64_driver_setenv_profile("SE64_TURN_QUANTUM", "262144");
    se64_driver_setenv_profile("SE64_CHILD_DISPATCH", "1");
    se64_driver_setenv_profile("SE64_MAIN_CONTINUE", "1");
    se64_driver_setenv_profile("SE64_MAIN_FULL_STACK", "1");
    se64_driver_setenv_profile("SE64_NATIVE_DXGI", "1");
    se64_driver_setenv_profile("SE64_NATIVE_D3D11", "1");
    se64_driver_setenv_profile("SE64_D3D11_SINGLE_VIEWPORT", "1");
    se64_driver_setenv_profile("SE64_D3D11_SINGLE_VIEWPORT_PROBE", "1");
    se64_driver_setenv_profile("SE64_CHILD_MS", "1000");
    se64_driver_setenv_profile("SE64_MAIN_STEPS", "1000000000000000");
    se64_driver_setenv_profile("SE64_MAIN_CALL_LIMIT", "2048");
    se64_driver_setenv_profile("SE64_CHILD_STEPS", "1000000000000000");
    se64_driver_setenv_profile("SE64_CHILD_CALL_LIMIT", "2048");
    se64_driver_setenv_profile("SE64_HOST_THREAD_STACK_MB", "256");
    se64_driver_setenv_profile("SE64_BODY_DIAGNOSTIC", "1");
    se64_driver_setenv_profile("SE64_DISPATCH_TRACE", "1");
    se64_driver_setenv_profile("SE64_HEAP_ARENA", "1");
    se64_driver_setenv_profile("SE64_HOST_POINTER_OUTSIDE", "1");
    se64_driver_setenv_profile("SE64_BODY_FAST", "1");
    if (se64_native_lib_dir[0])
        se64_driver_setenv_profile("SE64_BODY_ROOT", se64_native_lib_dir);
    {
        char redist[640];
        snprintf(redist, sizeof redist, "%s/redist-d3dx9_42.image", se64_files_dir);
        se64_driver_setenv_profile("SE64_REDIST_D3DX9_42_IMAGE", redist);
        snprintf(redist, sizeof redist, "%s/redist-x3daudio1_7.image", se64_files_dir);
        se64_driver_setenv_profile("SE64_REDIST_X3DAUDIO1_7_IMAGE", redist);
    }
    /* Event scripts are opt-in via se64.env. Present-count scripts remain available. */
    se64_driver_setenv_profile("SE64_SCRIPT_KEYS", "");
    se64_driver_setenv_profile("SE64_SCRIPT_EVENTS", "");
    se64_driver_setenv_profile("SE64_PREFS_PROFILE", "default");
    /* Native hot-kernel & CTD-fix defaults (overridable via se64.env). */
    se64_driver_setenv_profile("SE64_ENGFIXES", "1");
    se64_driver_setenv_profile("SE64_MNFIX", "2");
    se64_driver_setenv_profile("SE64_CTDFIXES", "1");
    se64_driver_apply_env_overrides();
    /* Control-file poller targets (docs/SE64-LIVECTL.md): the PRIMARY path is
     * the app-private files dir (app-owned, no FUSE ownership games); the
     * legacy run-dir path stays polled as a secondary target so the published
     * tmp+mv push procedure keeps working. Both are derived here (never
     * se64.env-settable); the poller itself only starts when se64.env says
     * SE64_LIVECTL=1. */
    {
        char ctl[640], alt[640];
        const char *base = se64_private_dir[0] ? se64_private_dir : se64_files_dir;
        int n = snprintf(ctl, sizeof ctl, "%s/se64.ctl", base);
        if (n < 0 || (size_t)n >= sizeof ctl)
            LOGE("se64.ctl path too long");
        else
            se64_driver_setenv_profile("SE64_LIVECTL_FILE", ctl);
        if (se64_private_dir[0] && strcmp(base, se64_files_dir) != 0) {
            n = snprintf(alt, sizeof alt, "%s/se64.ctl", se64_files_dir);
            if (n < 0 || (size_t)n >= sizeof alt)
                LOGE("se64.ctl alt path too long");
            else
                se64_driver_setenv_profile("SE64_LIVECTL_FILE_ALT", alt);
        }
    }
    /* Opt-in SE64 Co-op Android wiring: strict no-op (zero env vars, zero overhead)
     * when <runDir>/se64.coop is absent. When present, route AF_UNIX IPC socket to
     * app-private ext4/f2fs storage (se64_private_dir/coop-client.sock, matching
     * CoopSidecarManager because Android FUSE OBB storage cannot bind AF_UNIX) and
     * default SE64_COOP_ACTIVE_ACTORS=1 unless explicitly opted out. */
    {
        char coop_cfg[640];
        int cn = snprintf(coop_cfg, sizeof coop_cfg, "%s/se64.coop", se64_files_dir);
        if (cn > 0 && (size_t)cn < sizeof coop_cfg && access(coop_cfg, F_OK) == 0) {
            if (se64_private_dir[0] && (!getenv("SE64_COOP_IPC_SOCKET") || !*getenv("SE64_COOP_IPC_SOCKET"))) {
                char coop_sock[640];
                int sn = snprintf(coop_sock, sizeof coop_sock, "%s/coop-client.sock", se64_private_dir);
                if (sn > 0 && (size_t)sn < sizeof coop_sock && (size_t)sn < 108)
                    se64_driver_setenv_profile("SE64_COOP_IPC_SOCKET", coop_sock);
            }
            if (!getenv("SE64_COOP_ACTIVE_ACTORS") || !*getenv("SE64_COOP_ACTIVE_ACTORS")) {
                int want_active = 1;
                FILE *cf = fopen(coop_cfg, "r");
                if (cf) {
                    char cbuf[512];
                    while (fgets(cbuf, sizeof cbuf, cf)) {
                        if (strstr(cbuf, "active_actors = 0") || strstr(cbuf, "active_actors=0")) {
                            want_active = 0;
                            break;
                        }
                    }
                    fclose(cf);
                }
                se64_driver_setenv_profile("SE64_COOP_ACTIVE_ACTORS", want_active ? "1" : "0");
            }
        }
    }
    /* The Java-selected private profile is authoritative; env files cannot
     * redirect player saves into another profile or a disposable run. */
    if (!se64_profile_dir[0]) { LOGE("persistent player profile missing"); return 1; }
    se64_driver_setenv_profile("SE64_PERSISTENT_PROFILE", se64_profile_dir);
    if (se64_capture_profile_setup(se64_files_dir)) {
        LOGE("selected D3D11 capture profile cannot use run/captures");
        return 1;
    }
    {
        Se64ShaderCache cache;
        int cache_rc = se64_shader_cache_setup(se64_files_dir,
                         getenv("SE64_DXVK_COMPILER_THREADS"), &cache);
        if (cache_rc)
            LOGW("DXVK cache setup: %s (existing configuration retained)", strerror(errno));
        else
            LOGI("DXVK persistent state cache path=%s writable=%d compiler_threads=%u (0=auto) "
                 "max_frame_latency=%u relaxed_barriers=%u cached_dyn=%u flush_us=%u config=%s",
                 cache.cache_path, cache.writable, cache.compiler_threads,
                 cache.max_frame_latency, cache.relaxed_barriers,
                 cache.cached_dynamic, cache.min_flush_us, cache.config_path);
    }
    se64_diag_env();

    if (se64_driver_reset_run_state() != 0)
        return 1;

    {
        size_t bytes = 0;
        const char *profile = getenv("SE64_PREFS_PROFILE");
        int rc = se64_prefs_profile_setup(se64_files_dir, profile, &bytes);
        if (rc < 0) {
            /* Optional profile (install is O_EXCL and removed on failure): start with the stock prefs. */
            LOGE("preferences profile %s failed: %s; continuing without it", profile, strerror(errno));
        }
        if (rc > 0)
            LOGI("preferences profile=%s installed_bytes=%zu distinct_prefix_profile=1", profile, bytes);
    }

    {
        size_t bytes = 0;
        const char *update = getenv("SE64_PAPYRUS_BUDGET_MS");
        const char *postload = getenv("SE64_PAPYRUS_POSTLOAD_MS");
        int restored = 1;
        int rc = se64_papyrus_profile_apply(se64_files_dir, update, postload, &bytes, &restored);
        if (rc < 0) {
            /* Optional overlay: never stop the game; start with the original INI/default budgets. */
            LOGE("Papyrus budget profile (budget=%s postload=%s) failed: %s; continuing with default budgets (original INI %s)",
                 update ? update : "-", postload ? postload : "-", strerror(errno),
                 restored ? "restored" : "restore FAILED, file may still hold an earlier overlay");
        }
        if (rc > 0)
            LOGI("Papyrus budget profile budget_ms=%s postload_ms=%s staged_bytes=%zu distinct_prefix_profile=1",
                 update ? update : "-", postload ? postload : "-", bytes);
    }

#if defined(SE64_ANDROID_EXEC_DRIVER)
    {
        if (__atomic_load_n(&se64_display_rot_plus1, __ATOMIC_ACQUIRE) == 0) {
            int qrot = se64_query_android_display_rotation();
            if (qrot >= 0) {
                __atomic_store_n(&se64_display_rot_plus1, qrot + 1, __ATOMIC_RELEASE);
                se64_present_ahb_set_display_rotation(qrot);
                LOGI("SE64_PRESENT_AHB: queried Android display rotation=%d", qrot);
            }
        }
        {
            int rc = se64_present_ahb_prepare();
            if (rc > 0) {
                void *nw = se64_sdl_native_window();
                LOGI("SE64_PRESENT_AHB: prepared; initial window=%p (attaches later if NULL)", nw);
                if (se64_present_ahb_start(nw) != 0)
                    LOGW("SE64_PRESENT_AHB: presenter thread failed; driver stays on frame-shm");
            } else if (rc < 0) {
                LOGW("SE64_PRESENT_AHB: socketpair failed; driver stays on frame-shm");
            } else {
                LOGI("SE64_PRESENT_AHB: disabled by profile; frame-shm path");
            }
        }
        snprintf(executable, sizeof executable, "%s/libse64_driver_exec.so", se64_native_lib_dir);
        if (se64_private_dir[0] && (!getenv("SE64_JIT_CACHE_DIR") || !*getenv("SE64_JIT_CACHE_DIR"))) {
            char jit_cache[640];
            snprintf(jit_cache, sizeof jit_cache, "%s/jit-cache", se64_private_dir);
            (void)mkdir(jit_cache, 0700);
            se64_driver_setenv_profile("SE64_JIT_CACHE_DIR", jit_cache);
        }
        if (se64_native_lib_dir[0] && (!getenv("SE64_REVERB_PROFILE") || !*getenv("SE64_REVERB_PROFILE"))) {
            char rev_so[640];
            snprintf(rev_so, sizeof rev_so, "%s/libse64_original_reverb.so", se64_native_lib_dir);
            if (access(rev_so, R_OK) != 0)
                se64_driver_setenv_profile("SE64_REVERB_PROFILE", "approximate");
        }
        snprintf(input_shm, sizeof input_shm, "%s/input-state.bin", se64_files_dir);
        se64_driver_setenv_profile("SE64_INPUT_SHM", input_shm);
        snprintf(frame_shm, sizeof frame_shm, "%s/frame-shm.bin", se64_files_dir);
        se64_driver_setenv_profile("SE64_FRAME_SHM", frame_shm);
        /* nt85: Prepare shared 64-byte performance & live-visual control SHM (<runDir>/se64-perf-ctl.shm) */
        char perf_ctl_shm[640];
        uint64_t affinity_fast_mask = 0;
        snprintf(perf_ctl_shm, sizeof perf_ctl_shm, "%s/se64-perf-ctl.shm", se64_files_dir);
        {
            Se64PerfCtlShm64 *pctl = se64_perf_ctl_map_path(perf_ctl_shm, 1);
            if (pctl) {
                uint32_t cg = se64_perf_ctl_parse_color_env(getenv("SE64_COLOR_GRADE"));
                const char *cap_s = getenv("SE64_PRESENT_FPS_CAP");
                uint32_t base_fps = (cap_s && *cap_s) ? (uint32_t)strtoul(cap_s, NULL, 10) : 0u;
                if (base_fps > 240u) base_fps = 0u;
                __atomic_store_n(&pctl->color_grade, cg, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->base_fps, base_fps, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->effective_fps, base_fps, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->thermal_step, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->thermal_headroom_u, se64_perf_ctl_float_to_u32(-1.0f), __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->adpf_active, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->affinity_applied_lo, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->vfs_neg_hits, 0u, __ATOMIC_RELAXED);
                __atomic_store_n(&pctl->vfs_neg_stores, 0u, __ATOMIC_RELAXED);
                se64_driver_setenv_profile("SE64_PERF_CTL_SHM", perf_ctl_shm);
            }
            /* Compute big+mid fast-core mask on big.LITTLE SoCs (Snapdragon 6 Gen 1, 7s Gen 2, 8 Gen 1, 8 Elite, Dimensity) */
            const char *aff_env = getenv("SE64_PERF_AFFINITY");
            if (!(aff_env && aff_env[0] == '0' && aff_env[1] == '\0')) {
                SePerfTopology64 topo;
                if (se64_perf_topology64(&topo, "/sys") == SE64_PERF_OK && topo.nfreq >= 2) {
                    uint64_t allowed = se64_perf_allowed_cpus64();
                    uint64_t fast = (se64_perf_cluster_mask64(&topo.big) | se64_perf_cluster_mask64(&topo.mid)) & allowed;
                    /* Only pin the whole driver process off slow efficiency cores when
                     * there are >= 4 fast cores AND the lowest cluster is genuinely an
                     * efficiency cluster (< 2.6 GHz). On all-big SoCs like Snapdragon 8
                     * Elite (6x 3.53 GHz Perf + 2x 4.32 GHz Prime), pinning all threads
                     * to 2 Prime cores starves job/DXVK workers and spikes thermals;
                     * let ADPF schedule across all 8 fast cores instead. */
                    if (__builtin_popcountll(fast) >= 4 &&
                        topo.little.max_freq_khz > 0 &&
                        topo.little.max_freq_khz < 2600000u) {
                        affinity_fast_mask = fast;
                    }
                    LOGI("nt85 topology ncpu=%d nfreq=%d little=%d..%d(%u) mid=%d..%d(%u) big=%d..%d(%u) fast_mask=0x%llx",
                         topo.ncpu, topo.nfreq,
                         topo.little.first, topo.little.first + topo.little.count - 1, topo.little.max_freq_khz,
                         topo.mid.first, topo.mid.first + topo.mid.count - 1, topo.mid.max_freq_khz,
                         topo.big.first, topo.big.first + topo.big.count - 1, topo.big.max_freq_khz,
                         (unsigned long long)affinity_fast_mask);
                }
            }
            if (pctl) munmap(pctl, sizeof *pctl);
        }
        if (setenv("LD_LIBRARY_PATH", se64_native_lib_dir, 1) != 0) {
            LOGE("cannot set LD_LIBRARY_PATH=%s", se64_native_lib_dir);
            se64_present_ahb_stop();
            return 1;
        }
        /* Custom Vulkan driver loader setup (libse64_vk_loader.so via LD_PRELOAD in child only). */
        char vk_preload_path[PATH_MAX];
        char vk_status_path[PATH_MAX];
        char vk_tmp_dir[PATH_MAX];
        int vk_use_preload = 0;
        vk_preload_path[0] = '\0';
        snprintf(vk_status_path, sizeof vk_status_path, "%s/logs/vk_driver_active.txt", se64_files_dir);
        snprintf(vk_tmp_dir, sizeof vk_tmp_dir, "%s/vk_tmp", se64_files_dir);
        (void)mkdir(vk_tmp_dir, 0755);
        (void)setenv("SE64_VK_HOOK_DIR", se64_native_lib_dir, 1);
        (void)setenv("SE64_VK_TMP_DIR", vk_tmp_dir, 1);
        (void)setenv("SE64_VK_STATUS_FILE", vk_status_path, 1);
        {
            const char *vk_mode = getenv("SE64_VK_DRIVER");
            const char *vk_name = getenv("SE64_VK_DRIVER_NAME");
            const char *vk_dir  = getenv("SE64_VK_DRIVER_DIR");
            const char *vk_lib  = getenv("SE64_VK_DRIVER_LIB");
            if (!vk_mode || !vk_mode[0]) vk_mode = "auto";
            char turnip_so[PATH_MAX];
            snprintf(turnip_so, sizeof turnip_so, "%s/libvulkan_turnip.so", se64_native_lib_dir);
            snprintf(vk_preload_path, sizeof vk_preload_path, "%s/libse64_vk_loader.so", se64_native_lib_dir);
            int has_loader = (access(vk_preload_path, R_OK) == 0);
            int has_turnip = (access(turnip_so, R_OK) == 0);
            if (has_loader && (strcmp(vk_mode, "custom") == 0 ||
                               strcmp(vk_mode, "turnip") == 0 ||
                               (strcmp(vk_mode, "auto") == 0 && has_turnip))) {
                vk_use_preload = 1;
            }
            if (!vk_use_preload) {
                FILE *sfp = fopen(vk_status_path, "wb");
                if (sfp) {
                    fprintf(sfp, "Vulkan driver: System (mode=%s)\n", vk_mode);
                    fclose(sfp);
                }
            }
            __android_log_print(ANDROID_LOG_INFO, "se64drv",
                "vulkan_driver mode=%s preload=%d name=%s dir=%s lib=%s",
                vk_mode, vk_use_preload,
                (vk_name && vk_name[0]) ? vk_name : "-",
                (vk_dir  && vk_dir[0])  ? vk_dir  : "-",
                (vk_lib  && vk_lib[0])  ? vk_lib  : "-");
        }
        snprintf(log_path, sizeof log_path, "%s/logs/driver.log", se64_files_dir);
        se64_watch.capture.log_bytes = 0;
        se64_watch.capture.log_capped = 0;
        se64_watch.capture.log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (se64_watch.capture.log_fd >= 0) (void)fchmod(se64_watch.capture.log_fd, 0644);
        else LOGE("cannot open %s: %s", log_path, strerror(errno));
        if (pipe(pipes) != 0) {
            LOGE("driver output pipe failed: %s", strerror(errno));
            if (se64_watch.capture.log_fd >= 0) close(se64_watch.capture.log_fd);
            se64_present_ahb_stop();
            return 1;
        }
        se64_watch.capture.pipe_fd = pipes[0];
        {
            int flags = fcntl(se64_watch.capture.pipe_fd, F_GETFL, 0);
            if (flags < 0 || fcntl(se64_watch.capture.pipe_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
                LOGE("driver output pipe nonblocking setup failed: %s", strerror(errno));
                close(pipes[0]); close(pipes[1]);
                if (se64_watch.capture.log_fd >= 0) close(se64_watch.capture.log_fd);
                se64_present_ahb_stop();
                return 1;
            }
        }
        {
            pid_t parent_pid = getpid();
            child = fork();
            if (child == 0) {
                /* Kernel-enforced orphan protection: if com.plum.se64 dies for any reason
                 * (Recents swipe, Process.killProcess, LMK), the driver child dies immediately. */
                (void)prctl(PR_SET_PDEATHSIG, SIGKILL);
                if (getppid() != parent_pid) _exit(127);
            }
        }
        if (child < 0) {
            LOGE("fork driver failed: %s", strerror(errno));
            close(pipes[0]); close(pipes[1]);
            if (se64_watch.capture.log_fd >= 0) close(se64_watch.capture.log_fd);
            se64_present_ahb_stop();
            return 1;
        }
        if (child == 0) {
            int null_fd = open("/dev/null", O_RDONLY);
            close(pipes[0]);
            if (null_fd >= 0) { (void)dup2(null_fd, STDIN_FILENO); close(null_fd); }
            (void)dup2(pipes[1], STDOUT_FILENO);
            (void)dup2(pipes[1], STDERR_FILENO);
            if (pipes[1] > STDERR_FILENO) close(pipes[1]);
            driver_argv[0] = executable;
            driver_argv[1] = se64_image_path;
            driver_argv[2] = se64_input_path;
            driver_argv[3] = se64_output_path;
            driver_argv[4] = NULL;
            /* The process main stack is sized by exec from this limit. */
            if (se64_process_limits_prepare(STDERR_FILENO)) _exit(125);
            if (affinity_fast_mask) {
                uint64_t applied = 0; int aerr = 0;
                if (se64_perf_setaffinity64(0, affinity_fast_mask, &applied, &aerr) == SE64_PERF_OK && applied) {
                    Se64PerfCtlShm64 *cp = se64_perf_ctl_map_path(perf_ctl_shm, 0);
                    if (cp) {
                        __atomic_store_n(&cp->affinity_applied_lo, (uint32_t)(applied & 0xffffffffu), __ATOMIC_RELAXED);
                        munmap(cp, sizeof *cp);
                    }
                }
            }
            if (vk_use_preload && vk_preload_path[0]) {
                const char *prev_ld = getenv("LD_PRELOAD");
                if (prev_ld && prev_ld[0]) {
                    char combined[PATH_MAX * 2];
                    snprintf(combined, sizeof combined, "%s:%s", vk_preload_path, prev_ld);
                    (void)setenv("LD_PRELOAD", combined, 1);
                } else {
                    (void)setenv("LD_PRELOAD", vk_preload_path, 1);
                }
            }
            execv(executable, driver_argv);
            dprintf(STDERR_FILENO, "execv(%s) failed: %s\n", executable, strerror(errno));
            _exit(127);
        }
        close(pipes[1]);
        se64_present_ahb_parent_after_fork();
        se64_present_ahb_set_perf_target((int)child, perf_ctl_shm);
        LOGI("started verified headless driver child pid=%d path='%s'", (int)child, executable);
        __android_log_print(ANDROID_LOG_INFO, "se64drv", "launch argv=[%s] [%s] [%s] [%s] cwd=%s LD_LIBRARY_PATH=%s",
                            executable, se64_image_path, se64_input_path, se64_output_path,
                            se64_files_dir, se64_native_lib_dir);
        __android_log_print(ANDROID_LOG_INFO, "se64drv", "profile HEADLESS_WINDOW=1 SDL_VIDEODRIVER=se64-no-video SDL_AUDIODRIVER=dummy FRAME_SHM=%s FRAME_PNG_EVERY=0 DRIVER_FAST=1 QUIET_D3D11=1 TURN_QUANTUM=262144 CHILD_DISPATCH=1 MAIN_CONTINUE=1 MAIN_FULL_STACK=1 NATIVE_DXGI=1 NATIVE_D3D11=1", frame_shm);
        __android_log_print(ANDROID_LOG_INFO, "se64drv", "profile SINGLE_VIEWPORT=1 SINGLE_VIEWPORT_PROBE=1 CHILD_MS=1000 MAIN_STEPS=1000000000000000 MAIN_CALL_LIMIT=2048 CHILD_STEPS=1000000000000000 CHILD_CALL_LIMIT=2048 THREAD_STACK_MB=256 BODY_DIAGNOSTIC=1 HEAP_ARENA=1 HOST_POINTER_OUTSIDE=1 BODY_FAST=1");
        __android_log_print(ANDROID_LOG_INFO, "se64drv", "profile BODY_ROOT=%s REDIST_D3DX9_42_IMAGE=%s/redist-d3dx9_42.image REDIST_X3DAUDIO1_7_IMAGE=%s/redist-x3daudio1_7.image SCRIPT_KEYS=%s",
                            se64_native_lib_dir, se64_files_dir, se64_files_dir,
                            "3500:40:1,3504:40:0,4000:40:1,4004:40:0,10250:40:1,10254:40:0,10750:40:1,10754:40:0,11250:40:1,11254:40:0");
        /* The watchdog owns reaping, draining and exit logging from here on;
         * it runs even while the SDL main thread is paused (surface loss). */
        se64_capture_java_vm();
        se64_watch.child = child;
        snprintf(se64_watch.frame_shm_path, sizeof se64_watch.frame_shm_path, "%s", frame_shm);
        se64_watch.started_ms = se64_monotonic_ms();
        if (pthread_create(&watchdog, NULL, se64_driver_watchdog_thread, &se64_watch) != 0) {
            LOGE("pthread_create(watchdog) failed: %s", strerror(errno));
            kill(child, SIGKILL);
            (void)waitpid(child, NULL, 0);
            if (se64_watch.capture.log_fd >= 0) { close(se64_watch.capture.log_fd); se64_watch.capture.log_fd = -1; }
            return 1;
        }
        se64_notify_driver_started();
    }
#endif

#if defined(SE64_ANDROID_DRIVER)
    /* Run the driver on its own big-stack thread (the profile allows 256 MB
     * host thread stacks); SDL_main stays responsive for events/logging. */
    se64_capture_java_vm();
    if (se64_process_limits_prepare(STDERR_FILENO) || se64_driver_stack_attr(&attr)) {
        LOGE("required driver stack/file-limit profile unavailable");
        return 1;
    }
    use_attr = &attr;
    if (pthread_create(&thread, use_attr, se64_driver_thread, NULL) != 0) {
        LOGE("pthread_create(driver) failed: %s", strerror(errno));
        return 1;
    }
    se64_notify_driver_started();
#endif
    for (;;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            se64_player_sdl_event(&event);
            if (event.type == SDL_QUIT) {
#if defined(SE64_ANDROID_EXEC_DRIVER)
                /* App is being destroyed: hand the kill to the watchdog (the
                 * sole reaper) and wait for the bounded exit report. Surface
                 * loss/recreation never reaches this path, so the driver
                 * child survives it. */
                se64_watch.kill_request = 1;
                pthread_join(watchdog, NULL);
                se64_present_ahb_stop();
#endif
                LOGI("SDL_QUIT while driver running (driver exit so far %lld)", se64_driver_exit_code);
                return 0;
            }
#if defined(SE64_ANDROID_EXEC_DRIVER)
            /* AHB surface lifecycle: drop the child layer before the SDL
             * surface goes away and rebuild it (re-reading the possibly new
             * ANativeWindow) when we come back. DIDENTERBACKGROUND is a
             * second chance: the surface can die without WILLENTERBACKGROUND
             * in split-screen/multi-window. */
            if (event.type == SDL_APP_WILLENTERBACKGROUND ||
                event.type == SDL_APP_DIDENTERBACKGROUND) {
                se64_present_ahb_background();
            } else if (event.type == SDL_APP_DIDENTERFOREGROUND) {
                se64_present_ahb_foreground(se64_sdl_native_window());
            } else if (event.type == SDL_WINDOWEVENT &&
                       event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                se64_present_ahb_window_changed(se64_sdl_native_window());
            }
#endif
        }
#if defined(SE64_ANDROID_EXEC_DRIVER)
        {
            Uint32 now = SDL_GetTicks();
            if (now - last_report >= 5000) {
                LOGI("alive: driver_exit=%lld exit_kind=%d runtime_ms=%lld last_frame=%llu import(copied=%u verified=%u failed=%u bytes=%lld)",
                     se64_driver_exit_code, se64_watch.exit_kind, se64_watch.runtime_ms,
                     se64_watch.last_frame,
                     se64_import_copied, se64_import_verified,
                     se64_import_failed, se64_import_bytes);
                last_report = now;
            }
        }
#else
        {
            Uint32 now = SDL_GetTicks();
            if (now - last_report >= 5000) {
                LOGI("alive: driver_exit=%lld import(copied=%u verified=%u failed=%u bytes=%lld)",
                     se64_driver_exit_code, se64_import_copied, se64_import_verified,
                     se64_import_failed, se64_import_bytes);
                last_report = now;
            }
        }
#endif
#if defined(SE64_ANDROID_EXEC_DRIVER)
        /* R21 present3: keep re-reading the window identity so the presenter
         * attaches when SDL finally has a surface and re-attaches after every
         * surface recreation. 100 ms while waiting (fast attach), 1 s once
         * attached (only surface recreation is left to catch; the background
         * hooks cover the common path). Inert when the profile disabled the
         * AHB path (present3-off.env / any default profile). */
        if (se64_present_ahb_armed()) {
            Uint32 now = SDL_GetTicks();
            Uint32 every = se64_present_ahb_attached() ? 1000 : 100;
            if ((Uint32)(now - ahb_window_poll_ms) >= every) {
                void *nw;
                ahb_window_poll_ms = now;
                nw = se64_sdl_native_window();
                if (nw != ahb_window_seen) {
                    /* every SDL surface transition, bounded by the number of
                     * transitions: this is the line that proves attach timing */
                    LOGI("SE64_PRESENT_AHB: window observation %p -> %p", ahb_window_seen, nw);
                    ahb_window_seen = nw;
                }
                se64_present_ahb_window_update(nw);
            }
        }
#endif
        se64_player_poll_controllers();
        SDL_Delay(8);
    }
}

int SDL_main(int argc, char **argv)
{
    int i;
    LOGI("se64 main reached (driver build, argc=%d argv0=%s)",
         argc, argc > 0 && argv && argv[0] ? argv[0] : "-");
    {
        char version[64] = "";
        SDL_version v;
        SDL_GetVersion(&v);
        snprintf(version, sizeof version, "%d.%d.%d", v.major, v.minor, v.patch);
        LOGI("SDL runtime %s (compiled %d.%d.%d)", version,
             SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL);
    }
    for (i = 1; i < argc; ++i)
        LOGI("arg[%d]=%s", i, argv[i]);
#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
    /* Android_OnMouse drops events without an SDL_Window. The parent owns
     * the Android/JVM input surface; the exec child remains fully headless. */
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        LOGE("SDL parent input surface failed: %s",SDL_GetError());return 1;
    }
    se64_shell_window = SDL_CreateWindow("Skyrim SE input surface",0,0,1920,1080,
                          SDL_WINDOW_FULLSCREEN | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!se64_shell_window) {
        LOGE("SDL parent input surface failed: %s",SDL_GetError());return 1;
    }
    /* Note (freshapk): se64_run_defaults_provision(), se64_driver_setenv_profile(),
     * se64_driver_apply_env_overrides(), and se64_present_ahb_prepare()/start()
     * all run inside se64_driver_run() in strict order before fork(), so
     * fresh-install defaults (se64.env) take effect on first boot and baseline
     * profile defaults can never clobber se64.env overrides. */
#else
    if (SDL_Init(SDL_INIT_EVENTS) != 0) {
        LOGE("SDL_Init(EVENTS) failed: %s", SDL_GetError());
        return 1;
    }
#endif
    /* Wait for the Java side: Data import finished (or already present) and
     * the imported image/input paths wired in. */
    for (;;) {
        int image_ok = se64_image_path[0] && access(se64_image_path, R_OK) == 0;
        int input_ok = se64_input_path[0] && access(se64_input_path, R_OK) == 0;
        if (se64_import_done && se64_runtime_ready && image_ok && input_ok)
            break;
        {
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) {
                    LOGI("SDL_QUIT while waiting for inputs (import_done=%d runtime_ready=%d image=%d input=%d)",
                         se64_import_done, se64_runtime_ready, image_ok, input_ok);
                    return 0;
                }
            }
        }
        LOGW("waiting for app-storage inputs: import_done=%d runtime_ready=%d image=%d input=%d",
             se64_import_done, se64_runtime_ready, image_ok, input_ok);
        SDL_Delay(2000);
    }
    LOGI("inputs ready; starting the SE64 driver");
    {
        int rc = se64_driver_run();
#if defined(SE64_ANDROID_DRIVER) || defined(SE64_ANDROID_EXEC_DRIVER)
        if (se64_shell_window) {
            SDL_DestroyWindow(se64_shell_window);
            se64_shell_window = NULL;
        }
#endif
        SDL_Quit();
        return rc;
    }
}

#else /* stub shell with the animated present path */

int SDL_main(int argc, char **argv)
{
    SDL_Window *window;
    SDL_SysWMinfo wm;
    void *native_window = NULL;
    unsigned frame = 0, dxvk_frames = 0, sw_frames = 0;
    int use_dxvk = 0;
    int fps_cap = 30;
    const char *fps_env;
    Uint32 next;
    Uint32 last_report = SDL_GetTicks();
    unsigned report_frames = 0;
    int i;

    LOGI("se64 main reached (argc=%d argv0=%s)", argc, argc > 0 && argv && argv[0] ? argv[0] : "-");
    {
        char version[64] = "";
        SDL_version v;
        SDL_GetVersion(&v);
        snprintf(version, sizeof version, "%d.%d.%d", v.major, v.minor, v.patch);
        LOGI("SDL runtime %s (compiled %d.%d.%d)", version,
             SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL);
    }
    se64_diag_env();
    for (i = 1; i < argc; ++i)
        LOGI("arg[%d]=%s", i, argv[i]);

    fps_env = getenv("SE64_SHELL_FPS");
    if (fps_env && *fps_env) {
        int v = atoi(fps_env);
        if (v >= 0 && v <= 240)
            fps_cap = v;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        LOGE("SDL_Init(VIDEO|EVENTS) failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("SE64 shell", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                              1600, 2560, SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!window) {
        LOGE("SDL_CreateWindow failed: %s", SDL_GetError());
        return 1;
    }
    memset(&wm, 0, sizeof wm);
    SDL_VERSION(&wm.version);
    if (SDL_GetWindowWMInfo(window, &wm)) {
#if defined(SDL_VIDEO_DRIVER_ANDROID)
        if (wm.subsystem == SDL_SYSWM_ANDROID)
            native_window = wm.info.android.window;
#endif
    } else {
        LOGW("SDL_GetWindowWMInfo failed: %s", SDL_GetError());
    }
    if (!native_window) {
        /* subsystem enum is compile-time available; report it either way */
        LOGE("no Android ANativeWindow from SDL (subsystem=%d)", (int)wm.subsystem);
        SDL_DestroyWindow(window);
        return 1;
    }
    LOGI("window=%p ANativeWindow=%p", (void *)window, native_window);
    {
        int w = 0, h = 0;
        SDL_GetWindowSize(window, &w, &h);
        LOGI("SDL window size %dx%d", w, h);
    }

#if defined(SE64_ANDROID_DXVK)
    use_dxvk = se64_dxvk_init() == 0;
    LOGI("headless DXVK path %s (%s)", use_dxvk ? "active" : "inactive", se64_dxvk_status());
#else
    LOGI("built without the private DXVK libraries: software present path only");
#endif

    next = SDL_GetTicks();
    for (;;) {
        SDL_Event event;
        int presented = 0;
        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_QUIT:
                LOGI("SDL_QUIT after %u frames (dxvk=%u sw=%u)", frame, dxvk_frames, sw_frames);
                SDL_DestroyWindow(window);
                return 0;
            case SDL_WINDOWEVENT:
                if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                    LOGI("window size changed %dx%d", event.window.data1, event.window.data2);
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
                    LOGW("focus lost");
                break;
            default:
                break;
            }
        }
#if defined(SE64_ANDROID_DXVK)
        if (use_dxvk) {
            presented = se64_dxvk_present_frame(native_window, frame);
            if (presented)
                ++dxvk_frames;
        }
#endif
        if (!presented) {
            presented = se64_sw_present_frame(native_window, frame);
            if (presented)
                ++sw_frames;
        }
        if (presented)
            ++frame;
        ++report_frames;

        if (fps_cap > 0) {
            next += (Uint32)(1000 / fps_cap);
            {
                Uint32 now = SDL_GetTicks();
                if ((Sint32)(next - now) > 0)
                    SDL_Delay(next - now);
                else if ((Sint32)(now - next) > 1000)
                    next = now; /* resync after a stall (e.g. SAF import burst) */
            }
        }
        {
            Uint32 now = SDL_GetTicks();
            if (now - last_report >= 5000) {
                LOGI("alive: frame=%u dxvk=%u sw=%u fps=%.1f import(copied=%u verified=%u failed=%u bytes=%lld)",
                     frame, dxvk_frames, sw_frames, report_frames * 1000.0 / (double)(now - last_report),
                     se64_import_copied, se64_import_verified, se64_import_failed, se64_import_bytes);
                last_report = now;
                report_frames = 0;
            }
        }
    }
}
#endif /* SE64_ANDROID_DRIVER */
