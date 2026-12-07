// Clean-room Custom Vulkan Driver Loader for Skyrim SE64 Android.
// Loaded via LD_PRELOAD into libse64_driver_exec.so when a custom Vulkan driver
// (Adrenotools .zip / .so) or bundled Mesa Turnip is requested.
//
// Design:
//   - Intercepts vkGetInstanceProcAddr / vkGetDeviceProcAddr (the sole Vulkan symbol
//     imported by DXVK libse64_d3d11.so / libse64_dxgi.so and queried by AHB present).
//   - Uses libadrenotools (BSD-2-Clause) isolated linker namespace so custom Qualcomm/Turnip
//     drivers never conflict with Android's system libvulkan.so; falls back to direct dlopen()
//     for standalone ICDs and safely falls back to System Vulkan (RTLD_NEXT) on ANY load
//     or adapter-probe failure (zero crash guarantee).
//   - Two-stage SELinux-safe GPU detection (/sys/class/kgsl + vkGetPhysicalDeviceProperties).
//   - Zero _Thread_local / __thread (Gate G2 compliant).

#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <adrenotools/driver.h>
#include <vulkan/vulkan.h>

#define VKLOGI(...) __android_log_print(ANDROID_LOG_INFO,  "se64vk", __VA_ARGS__)
#define VKLOGW(...) __android_log_print(ANDROID_LOG_WARN,  "se64vk", __VA_ARGS__)

namespace {

pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
PFN_vkGetInstanceProcAddr g_active_gipa = nullptr;
PFN_vkGetDeviceProcAddr   g_active_gdpa = nullptr;
PFN_vkGetInstanceProcAddr g_sys_gipa    = nullptr;
PFN_vkGetDeviceProcAddr   g_sys_gdpa    = nullptr;
void *g_custom_handle = nullptr;
void *g_sys_handle    = nullptr;
char  g_summary[512]  = "Vulkan driver: System (default)";

void write_status_line(const char *line) {
    std::snprintf(g_summary, sizeof(g_summary), "%s", line ? line : "Vulkan driver: System");
    VKLOGI("%s", g_summary);
    std::fprintf(stderr, "se64_vk_loader: %s\n", g_summary);
    std::fflush(stderr);
    const char *sf = std::getenv("SE64_VK_STATUS_FILE");
    if (sf && sf[0]) {
        std::string tmp = std::string(sf) + ".tmp";
        FILE *fp = std::fopen(tmp.c_str(), "wb");
        if (fp) {
            std::fprintf(fp, "%s\n", g_summary);
            std::fclose(fp);
            ::rename(tmp.c_str(), sf);
        }
    }
}

void resolve_system_vulkan() {
    if (g_sys_gipa) return;
    g_sys_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(RTLD_NEXT, "vkGetInstanceProcAddr"));
    g_sys_gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(RTLD_NEXT, "vkGetDeviceProcAddr"));
    if (!g_sys_gipa) {
        g_sys_handle = dlopen("/system/lib64/libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_sys_handle) g_sys_handle = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (g_sys_handle) {
            g_sys_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(g_sys_handle, "vkGetInstanceProcAddr"));
            g_sys_gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(g_sys_handle, "vkGetDeviceProcAddr"));
        }
    }
}

bool probe_vulkan_adapter(PFN_vkGetInstanceProcAddr gipa, std::string *out_name, uint32_t *out_vendor) {
    if (out_vendor) *out_vendor = 0;
    if (!gipa) return false;
    auto createInst = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!createInst) return false;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (createInst(&ici, nullptr, &inst) != VK_SUCCESS || !inst) return false;
    auto enumDevs    = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
    auto getProps    = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
    auto destroyInst = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
    uint32_t count = 0;
    bool ok = enumDevs && enumDevs(inst, &count, nullptr) == VK_SUCCESS && count > 0;
    if (ok && getProps) {
        VkPhysicalDevice dev = VK_NULL_HANDLE;
        uint32_t one = 1;
        if (enumDevs(inst, &one, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE) {
            VkPhysicalDeviceProperties props{};
            getProps(dev, &props);
            if (out_name) *out_name = props.deviceName;
            if (out_vendor) *out_vendor = props.vendorID;
        }
    }
    if (destroyInst) destroyInst(inst, nullptr);
    return ok;
}

std::string read_kgsl_model() {
    FILE *fp = std::fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r");
    if (!fp) return {};
    char buf[128]{};
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
    std::fclose(fp);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) --n;
    return std::string(buf, n);
}

bool is_adreno_6xx(const std::string &gpu_name, uint32_t vendor_id) {
    if (vendor_id != 0 && vendor_id != 0x5143u) return false;
    for (size_t i = 0; i < gpu_name.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(gpu_name[i]))) {
            return gpu_name[i] == '6';
        }
    }
    return false;
}

bool file_exists(const std::string &p) {
    struct stat st{};
    return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string ensure_trailing_slash(const std::string &d) {
    if (d.empty()) return d;
    return (d.back() == '/') ? d : (d + "/");
}

bool try_load_driver(const std::string &hook_dir,
                     const std::string &tmp_dir,
                     const std::string &drv_dir_in,
                     const std::string &drv_lib,
                     const std::string &display_name,
                     std::string *out_adapter,
                     std::string *out_err) {
    std::string drv_dir = ensure_trailing_slash(drv_dir_in);
    std::string full_path = drv_dir + drv_lib;
    if (!file_exists(full_path)) {
        if (out_err) *out_err = "driver file not found: " + full_path;
        return false;
    }

    const char *tmp_arg = tmp_dir.empty() ? nullptr : tmp_dir.c_str();
    const char *hook_arg = hook_dir.empty() ? nullptr : hook_dir.c_str();

    void *h = nullptr;
    if (hook_arg) {
        h = adrenotools_open_libvulkan(
            RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM,
            tmp_arg, hook_arg,
            drv_dir.c_str(), drv_lib.c_str(),
            nullptr, nullptr
        );
    }
    bool via_adreno = (h != nullptr);
    if (!h) {
        // Standalone ICD fallback for non-Adreno or non-hooked custom .so drivers.
        h = dlopen(full_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    }
    if (!h) {
        const char *dle = dlerror();
        if (out_err) *out_err = std::string("load failed (") + (dle ? dle : "unknown") + ")";
        return false;
    }

    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(h, "vkGetInstanceProcAddr"));
    if (!gipa) gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(h, "vk_icdGetInstanceProcAddr"));
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(h, "vkGetDeviceProcAddr"));
    if (!gipa) {
        dlclose(h);
        if (out_err) *out_err = "missing vkGetInstanceProcAddr symbol";
        return false;
    }

    std::string adapter;
    uint32_t vendor = 0;
    if (!probe_vulkan_adapter(gipa, &adapter, &vendor)) {
        dlclose(h);
        if (out_err) *out_err = "adapter probe returned 0 Vulkan devices";
        return false;
    }

    g_custom_handle = h;
    g_active_gipa   = gipa;
    g_active_gdpa   = gdpa;
    if (out_adapter) *out_adapter = adapter;

    char msg[512];
    std::snprintf(msg, sizeof(msg),
                  "Vulkan driver: %s (%s, loader=%s, path=%s)",
                  display_name.empty() ? drv_lib.c_str() : display_name.c_str(),
                  adapter.empty() ? "unknown" : adapter.c_str(),
                  via_adreno ? "adrenotools" : "dlopen",
                  full_path.c_str());
    write_status_line(msg);
    return true;
}

void init_vulkan_loader() {
    resolve_system_vulkan();
    g_active_gipa = g_sys_gipa;
    g_active_gdpa = g_sys_gdpa;

    const char *mode_env = std::getenv("SE64_VK_DRIVER");
    std::string mode = (mode_env && mode_env[0]) ? mode_env : "auto";
    for (char &ch : mode) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    std::string hook_dir = std::getenv("SE64_VK_HOOK_DIR") ? std::getenv("SE64_VK_HOOK_DIR") : "";
    std::string tmp_dir  = std::getenv("SE64_VK_TMP_DIR")  ? std::getenv("SE64_VK_TMP_DIR")  : "";
    std::string drv_dir  = std::getenv("SE64_VK_DRIVER_DIR") ? std::getenv("SE64_VK_DRIVER_DIR") : "";
    std::string drv_lib  = std::getenv("SE64_VK_DRIVER_LIB") ? std::getenv("SE64_VK_DRIVER_LIB") : "";
    std::string drv_name = std::getenv("SE64_VK_DRIVER_NAME") ? std::getenv("SE64_VK_DRIVER_NAME") : "";

    std::string kgsl = read_kgsl_model();
    std::string sys_gpu;
    uint32_t sys_vendor = 0;
    (void)probe_vulkan_adapter(g_sys_gipa, &sys_gpu, &sys_vendor);
    std::string detected_gpu = !sys_gpu.empty() ? sys_gpu : kgsl;

    if (mode == "system") {
        char msg[384];
        std::snprintf(msg, sizeof(msg), "Vulkan driver: System (selected, gpu='%s')",
                      detected_gpu.empty() ? "unknown" : detected_gpu.c_str());
        write_status_line(msg);
        return;
    }

    if (mode == "custom") {
        std::string adapter, err;
        if (!drv_dir.empty() && !drv_lib.empty() &&
            try_load_driver(hook_dir, tmp_dir, drv_dir, drv_lib,
                            drv_name.empty() ? drv_lib : drv_name, &adapter, &err)) {
            return;
        }
        char msg[512];
        std::snprintf(msg, sizeof(msg),
                      "Vulkan driver: System fallback (custom '%s' failed: %s; gpu='%s')",
                      drv_name.empty() ? drv_lib.c_str() : drv_name.c_str(),
                      err.empty() ? "missing path/lib" : err.c_str(),
                      detected_gpu.empty() ? "unknown" : detected_gpu.c_str());
        VKLOGW("%s", msg);
        write_status_line(msg);
        return;
    }

    // Mode == "turnip" or "auto"
    std::string bundled_turnip = ensure_trailing_slash(hook_dir) + "libvulkan_turnip.so";
    bool has_bundled_turnip = file_exists(bundled_turnip);
    bool want_turnip = (mode == "turnip") || (mode == "auto" && has_bundled_turnip && is_adreno_6xx(detected_gpu, sys_vendor));
    if (want_turnip && has_bundled_turnip) {
        std::string adapter, err;
        if (try_load_driver(hook_dir, tmp_dir, hook_dir, "libvulkan_turnip.so",
                            "Bundled Mesa Turnip", &adapter, &err)) {
            return;
        }
        char msg[512];
        std::snprintf(msg, sizeof(msg),
                      "Vulkan driver: System fallback (Bundled Turnip failed: %s; gpu='%s')",
                      err.c_str(), detected_gpu.empty() ? "unknown" : detected_gpu.c_str());
        VKLOGW("%s", msg);
        write_status_line(msg);
        return;
    }

    char msg[384];
    std::snprintf(msg, sizeof(msg), "Vulkan driver: System (mode=%s, gpu='%s')",
                  mode.c_str(), detected_gpu.empty() ? "unknown" : detected_gpu.c_str());
    write_status_line(msg);
}

}  // namespace

extern "C" {

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *pName) {
    pthread_once(&g_init_once, init_vulkan_loader);
    if (!g_active_gipa) return nullptr;
    return g_active_gipa(instance, pName);
}

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *pName) {
    pthread_once(&g_init_once, init_vulkan_loader);
    if (g_active_gdpa) return g_active_gdpa(device, pName);
    if (g_sys_gdpa) return g_sys_gdpa(device, pName);
    return nullptr;
}

}  // extern "C"
