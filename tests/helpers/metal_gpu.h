#ifndef WSAP_TEST_METAL_GPU_H
#define WSAP_TEST_METAL_GPU_H

#import <Metal/Metal.h>

#include <assert.h>
#include <stddef.h>

#include <wui_tk/gpu.h>

/* Creates the Metal context of a test, which the caller destroys with
 * wui_tk_gpu_destroy(). Returns NULL when the test cannot run: macOS reports no
 * Metal device, or wui_tk has no Metal backend in this build. Any other failure
 * is a defect, such as a shader that does not compile, so it aborts the test
 * instead of passing for a missing device. */
static inline wui_tk_gpu_context *test_metal_gpu_create(void)
{
#ifdef WUI_TK_ENABLE_METAL
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device)
        return NULL;
    [device release];
    wui_tk_gpu_context *gpu = wui_tk_gpu_create(NULL);
    assert(gpu && "a Metal device exists, but wui_tk cannot use it");
    wui_tk_gpu_native_handles handles = {0};
    assert(wui_tk_gpu_get_native_handles(gpu, &handles));
    assert(handles.backend == WUI_TK_GPU_BACKEND_METAL && handles.metal_device);
    return gpu;
#else
    return NULL;
#endif
}

#endif
