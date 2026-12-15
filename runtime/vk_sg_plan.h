// The subgroup plan: which shader stages get requiredSubgroupSize, which lane count the translator is told per
// stage, and the checks around it. Plain integers (Vulkan's bit values), no Vulkan headers, so that
// tests/sg_plan_check.c runs it without a GPU. vk_caps.c and vk_pipeline.c call it.
#pragma once
#include <stdint.h>

enum {   // VkShaderStageFlagBits
    SG_STAGE_VERTEX = 0x1,
    SG_STAGE_FRAGMENT = 0x10,
    SG_STAGE_COMPUTE = 0x20,
};
enum {   // VkSubgroupFeatureFlagBits the translated shaders use: Ryujinx declares them in every module
    SG_OP_BASIC = 0x1,
    SG_OP_VOTE = 0x2,
    SG_OP_BALLOT = 0x8,
    SG_OP_SHUFFLE = 0x10,
    SG_OP_NEEDED = SG_OP_BASIC | SG_OP_VOTE | SG_OP_BALLOT | SG_OP_SHUFFLE,
};
static const uint32_t sg_plan_stage[3] = {SG_STAGE_VERTEX, SG_STAGE_FRAGMENT, SG_STAGE_COMPUTE};   // vs, fs, cs

typedef struct {
    uint32_t pin_stages;   // stages created with requiredSubgroupSize = want
    uint32_t told[3];      // lanes the translator is told for vs, fs, cs
    uint32_t below32;      // stages told fewer than 32 lanes: a Maxwell warp spans several subgroups there, and the
                           // translator's ballots, votes and shuffles see only part of it (no emulation exists)
} SgPlan;

// size_control: VkPhysicalDeviceVulkan13Features.subgroupSizeControl; pin_on: the VK_SUBGROUP_PIN setting;
// want: VK_SUBGROUP (32); min, max, required_stages: VkPhysicalDeviceVulkan13Properties; device_size:
// VkPhysicalDeviceSubgroupProperties.subgroupSize, what an unpinned stage runs at (SPIR-V 1.3, no varying size).
static inline SgPlan sg_plan(int size_control, int pin_on, uint32_t want, uint32_t min, uint32_t max,
                             uint32_t required_stages, uint32_t device_size) {
    SgPlan p = {0, {0, 0, 0}, 0};
    int pin = size_control && pin_on && min <= want && want <= max;
    p.pin_stages = pin ? required_stages : 0;
    for (int i = 0; i < 3; i++) {
        p.told[i] = p.pin_stages & sg_plan_stage[i] ? want : device_size;
        if (p.told[i] < 32) p.below32 |= sg_plan_stage[i];
    }
    return p;
}

// The stages (of vs, fs, cs) whose subgroup operations lack one of SG_OP_NEEDED: supported_stages and
// supported_ops are VkPhysicalDeviceSubgroupProperties.supportedStages and .supportedOperations.
static inline uint32_t sg_ops_missing_stages(uint32_t supported_stages, uint32_t supported_ops) {
    uint32_t all = SG_STAGE_VERTEX | SG_STAGE_FRAGMENT | SG_STAGE_COMPUTE;
    if ((supported_ops & SG_OP_NEEDED) != SG_OP_NEEDED) return all;
    return all & ~supported_stages;
}

// Whether a compute workgroup of local[0..2] invocations may be pinned to `size` lanes:
// VUID-VkPipelineShaderStageCreateInfo-pNext-02756 asks local_x * local_y * local_z <=
// maxComputeWorkgroupSubgroups * requiredSubgroupSize. max_wg_subgroups 0 means unknown: allowed.
static inline int sg_pin_fits(const uint32_t local[3], uint32_t max_wg_subgroups, uint32_t size) {
    if (!max_wg_subgroups) return 1;
    uint64_t n = (uint64_t)local[0] * local[1] * local[2];
    return n <= (uint64_t)max_wg_subgroups * size;
}
