// Vulkan Memory Allocator implementation (AMD, MIT; from the MSYS2 package vulkan-memory-allocator, not copied).
// VMA is C++ only, so this is the one C++ file of the runtime; the rest uses the C interface of vk_mem_alloc.h.
#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 1
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#include <vulkan/vulkan.h>
// VMA annotates only some of its pointers; clang reports every other one, 10,000 lines that bury the rest of the log.
#pragma clang diagnostic ignored "-Wnullability-completeness"
#include "vk_mem_alloc.h"
