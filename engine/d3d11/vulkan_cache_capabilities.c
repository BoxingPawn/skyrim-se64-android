/* Read-only native Vulkan inventory. No surface, device, queue or game input. */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void json_string(const char *text)
{
    putchar('"');
    for (; *text; ++text) {
        unsigned char ch = (unsigned char)*text;
        if (ch == '"' || ch == '\\') putchar('\\');
        if (ch < 32) printf("\\u%04x", ch); else putchar(ch);
    }
    putchar('"');
}

int main(void)
{
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo create = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkInstance instance;
    app.pApplicationName = "se64-shaderwarm-inventory";
    app.apiVersion = VK_API_VERSION_1_1;
    create.pApplicationInfo = &app;
    if (vkCreateInstance(&create, NULL, &instance) != VK_SUCCESS) return 2;
    uint32_t count = 0;
    if (vkEnumeratePhysicalDevices(instance, &count, NULL) != VK_SUCCESS || !count || count > 32) return 2;
    VkPhysicalDevice devices[32];
    if (vkEnumeratePhysicalDevices(instance, &count, devices) != VK_SUCCESS) return 2;
    printf("{\"devices\":[");
    for (unsigned i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties props;
        uint32_t extensions_count = 0;
        vkGetPhysicalDeviceProperties(devices[i], &props);
        if (vkEnumerateDeviceExtensionProperties(devices[i], NULL, &extensions_count, NULL) != VK_SUCCESS || extensions_count > 8192) return 2;
        VkExtensionProperties *extensions = calloc(extensions_count, sizeof *extensions);
        if (!extensions || vkEnumerateDeviceExtensionProperties(devices[i], NULL, &extensions_count, extensions) != VK_SUCCESS) return 2;
        int gpl = 0, pipeline_library = 0, feature = 0;
        for (unsigned k = 0; k < extensions_count; ++k) {
            gpl |= !strcmp(extensions[k].extensionName, "VK_EXT_graphics_pipeline_library");
            pipeline_library |= !strcmp(extensions[k].extensionName, "VK_KHR_pipeline_library");
        }
#ifdef VK_EXT_graphics_pipeline_library
        if (gpl) {
            VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT library = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT };
            VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features.pNext = &library;
            vkGetPhysicalDeviceFeatures2(devices[i], &features);
            feature = library.graphicsPipelineLibrary != 0;
        }
#endif
        if (i) putchar(',');
        printf("{\"name\":"); json_string(props.deviceName);
        printf(",\"vendor_id\":%u,\"device_id\":%u,\"api_version\":%u,\"driver_version\":%u,"
               "\"VK_EXT_graphics_pipeline_library\":%s,\"VK_KHR_pipeline_library\":%s,"
               "\"graphicsPipelineLibrary\":%s,\"pipelineCacheUUID\":\"",
               props.vendorID, props.deviceID, props.apiVersion, props.driverVersion,
               gpl ? "true" : "false", pipeline_library ? "true" : "false", feature ? "true" : "false");
        for (unsigned k = 0; k < VK_UUID_SIZE; ++k) printf("%02x", props.pipelineCacheUUID[k]);
        printf("\",\"extensions\":[");
        for (unsigned k = 0; k < extensions_count; ++k) {
            if (k) putchar(','); json_string(extensions[k].extensionName);
        }
        printf("]}"); free(extensions);
    }
    printf("]}\n");
    vkDestroyInstance(instance, NULL);
    return 0;
}
