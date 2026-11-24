#include "se64_present_dxvk.h"
#include "se64_diagnostics.h"

#include <android/log.h>
#include <android/native_window.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <d3d11.h>

#define LOG_TAG "se64-present-dxvk"
#define LOGI(...) ((void)__android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__))
#define LOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__))

namespace {

struct D3d11State {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11Texture2D *target = nullptr;
    ID3D11RenderTargetView *target_view = nullptr;
    ID3D11Texture2D *staging = nullptr;
    unsigned width = 0, height = 0;
    unsigned presents = 0;
    char status[160] = "uninitialized";
};

D3d11State g;

void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.status, sizeof g.status, fmt, ap);
    va_end(ap);
}

HRESULT rebuild_targets(unsigned width, unsigned height) {
    if (g.target && g.width == width && g.height == height)
        return S_OK;
    if (g.staging) { g.staging->Release(); g.staging = nullptr; }
    if (g.target_view) { g.target_view->Release(); g.target_view = nullptr; }
    if (g.target) { g.target->Release(); g.target = nullptr; }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width; desc.Height = height; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc = {1, 0};
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    HRESULT hr = g.device->CreateTexture2D(&desc, nullptr, &g.target);
    if (FAILED(hr)) { set_status("CreateTexture2D rt hr=0x%lx", (unsigned long)hr); return hr; }
    hr = g.device->CreateRenderTargetView(g.target, nullptr, &g.target_view);
    if (FAILED(hr)) { set_status("CreateRenderTargetView hr=0x%lx", (unsigned long)hr); return hr; }
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0;
    hr = g.device->CreateTexture2D(&desc, nullptr, &g.staging);
    if (FAILED(hr)) { set_status("CreateTexture2D staging hr=0x%lx", (unsigned long)hr); return hr; }
    g.width = width; g.height = height;
    LOGI("targets rebuilt %ux%u", width, height);
    return S_OK;
}

} /* namespace */

extern "C" int se64_dxvk_init(void) {
    if (g.device) return 0;
    D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0, actual = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   &requested, 1, D3D11_SDK_VERSION,
                                   &g.device, &actual, &g.context);
    if (FAILED(hr) || !g.device || !g.context) {
        set_status("D3D11CreateDevice hr=0x%lx (headless DXVK unavailable)", (unsigned long)hr);
        LOGE("%s", g.status);
        if (g.device) { g.device->Release(); g.device = nullptr; }
        if (g.context) { g.context->Release(); g.context = nullptr; }
        return -1;
    }
    set_status("D3D11 hardware device ok (feature level 0x%x)", (unsigned)actual);
    LOGI("%s", g.status);
    return 0;
}

extern "C" const char *se64_dxvk_status(void) { return g.status; }

extern "C" int se64_dxvk_present_frame(void *window_raw, unsigned frame) {
    ANativeWindow *window = (ANativeWindow *)window_raw;
    if (!window || !g.device || !g.context || !g.target_view || !g.staging)
        return 0;
    ANativeWindow_acquire(window);
    int32_t ww = ANativeWindow_getWidth(window), wh = ANativeWindow_getHeight(window);
    if (ww <= 0 || wh <= 0) { ANativeWindow_release(window); return 0; }
    if (FAILED(rebuild_targets((unsigned)ww, (unsigned)wh))) { ANativeWindow_release(window); return 0; }

    /* Same animated gradient family as the software path, drawn by the GPU. */
    const float color[4] = {
        (frame * 0.0113f),            /* red ramps with time */
        ((frame * 3u) & 255u) / 255.0f, /* green marches in lockstep with se64_sw_fill_row */
        0.5f, 1.0f,
    };
    g.context->ClearRenderTargetView(g.target_view, color);
    g.context->CopyResource(g.staging, g.target);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    HRESULT hr = g.context->Map(g.staging, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        set_status("staging Map hr=0x%lx", (unsigned long)hr);
        ANativeWindow_release(window);
        return 0;
    }
    ANativeWindow_Buffer buffer{};
    ARect bounds{};
    int rc = ANativeWindow_setBuffersGeometry(window, ww, wh, WINDOW_FORMAT_RGBA_8888);
    if (rc == 0)
        rc = ANativeWindow_lock(window, &buffer, &bounds);
    if (rc == 0) {
        /* R8G8B8A8_UNORM rows are byte-identical to WINDOW_FORMAT_RGBA_8888. */
        const int rows = std::min<int>(buffer.height, (int)g.height);
        const int cols = std::min<int>(buffer.width, (int)g.width);
        for (int y = 0; y < rows; ++y) {
            const unsigned char *src = (const unsigned char *)mapped.pData + (size_t)y * mapped.RowPitch;
            unsigned char *dst = (unsigned char *)buffer.bits + (size_t)y * (size_t)buffer.stride * 4u;
            std::memcpy(dst, src, (size_t)cols * 4u);
        }
        se64_diag_presented();
        se64_diag_capture_rgba(mapped.pData, g.width, g.height, mapped.RowPitch);
        ANativeWindow_unlockAndPost(window);
        ++g.presents;
    } else {
        set_status("ANativeWindow rc=%d", rc);
    }
    g.context->Unmap(g.staging, 0);
    ANativeWindow_release(window);
    return rc == 0 ? 1 : 0;
}
