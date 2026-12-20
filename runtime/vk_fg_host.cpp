// The three SDK entry points the FidelityFX backend (ffx_vk.cpp) and the upscaler need from the host app, for FSR 3.1
// alone: the blob lookup (the upscaler's blobs from vk_fsr3.cpp), the wave size (wave32 only) and the frame generation
// swapchain hook (frame generation is not built, so it does nothing). Frame interpolation and optical flow are not linked.
// The lookup and the stub's shape follow LAS / upstream valentderah v0.5.1 runtime/vk_fg.cpp (MIT).
#include "vk_fsr3.h"

#include <string.h>

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <ffx_shader_blobs.h>

// host.h is C++-unsafe here (its C linkage is not in an extern block): the one function used is declared as the C host has it.
extern "C" void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

extern "C" FfxErrorCode ffxGetPermutationBlobByIndex(FfxEffect effect, FfxPass pass, FfxBindStage, uint32_t options,
                                                     FfxShaderBlob *out) {
    if (effect == FFX_EFFECT_FSR3UPSCALER && vk_fsr3_blob(pass, options, out)) return FFX_OK;
    rt_log("fg: no shader for effect %d pass %d", (int)effect, (int)pass);
    return FFX_ERROR_INVALID_ARGUMENT;
}

extern "C" FfxErrorCode ffxIsWave64(FfxEffect, uint32_t, bool &wave64) {
    wave64 = false;  // (only wave32 blobs: the backend then asks for no subgroup size)
    return FFX_OK;
}

// The backend's hook into its frame interpolation swapchain: frame generation is not built.
FfxErrorCode ffxSetFrameGenerationConfigToSwapchainVK(FfxFrameGenerationConfig const *) { return FFX_OK; }
