// Offscreen probe only. No Android/SDL surface is requested or fabricated.
//
// R21 present2 (pure GPU option A), opt-in device extensions: with
// SE64_PRESENT_AHB=1 the D3D11 device gains exactly what an AHardwareBuffer
// blit needs - VK_ANDROID_external_memory_android_hardware_buffer (import
// the app's buffers as VkImages), VK_KHR_external_semaphore_fd (hand the app
// a SYNC_FD per frame, import its release fences) and
// VK_KHR_external_memory_fd (spec-level promotion requirement of the AHB
// extension). The instance side stays empty: the instance is Vulkan 1.1 and
// these are device-level capabilities, so no instance extension is added.
//
// Names are intersected with the ADAPTER's supported list because
// DxvkAdapter::createDevice merges m_extraExtensions unconditionally - one
// unsupported name would fail device creation for every game. All three must
// be supported, else the set stays empty for that adapter (the driver hook
// then fails its device-level entry-point probe, logs loudly, disarms and
// the shm path keeps presenting; nothing gets weaker than the shipped
// build). Without the env var every entry point keeps its exact shipped
// behaviour: empty sets, no queries, no globals - the shipped providers'
// code path is byte-for-byte reachable.
#include "dxvk_platform_exts.h"

#include "dxvk_instance.h"
#include "dxvk_adapter.h"

#include <cstdlib>
#include <utility>
#include <vector>

namespace dxvk {
  namespace {
    bool se64_present_ahb_enabled() {
      const char* v = ::getenv("SE64_PRESENT_AHB");
      return v && v[0] == '1' && !v[1];
    }

    const char* const kSe64AhbDeviceExts[] = {
      "VK_ANDROID_external_memory_android_hardware_buffer",
      "VK_KHR_external_semaphore_fd",
      "VK_KHR_external_memory_fd",
    };

    /* filled by initDeviceExtensions (instance ctor, after adapter
     * enumeration, before any device creation); index = adapter id */
    std::vector<DxvkNameSet> g_se64AhbAdapterExts;
  }

  DxvkPlatformExts DxvkPlatformExts::s_instance;

  std::string_view DxvkPlatformExts::getName(){return "SE64 offscreen probe (no window surface)";}

  DxvkNameSet DxvkPlatformExts::getInstanceExtensions(){
    return DxvkNameSet();
  }

  DxvkNameSet DxvkPlatformExts::getDeviceExtensions(uint32_t adapterId){
    if (!se64_present_ahb_enabled())
      return DxvkNameSet();
    return adapterId < g_se64AhbAdapterExts.size()
      ? g_se64AhbAdapterExts[adapterId]
      : DxvkNameSet();
  }

  void DxvkPlatformExts::initInstanceExtensions(){}

  void DxvkPlatformExts::initDeviceExtensions(const DxvkInstance* instance){
    g_se64AhbAdapterExts.clear();
    if (!se64_present_ahb_enabled())
      return;
    for (uint32_t i = 0; ; ++i) {
      Rc<DxvkAdapter> adapter = instance->enumAdapters(i);
      if (adapter == nullptr)
        break;
      DxvkNameSet supported = DxvkNameSet::enumDeviceExtensions(
        adapter->vki(), adapter->handle());
      DxvkNameSet wanted;
      bool all_supported = true;
      for (const char* e : kSe64AhbDeviceExts) {
        if (supported.supports(e))
          wanted.add(e);
        else
          all_supported = false;
      }
      /* all-or-nothing: a partial set cannot run the blit path anyway and an
       * empty set disarms the hook cleanly */
      g_se64AhbAdapterExts.push_back(
        all_supported ? std::move(wanted) : DxvkNameSet());
    }
  }
}
