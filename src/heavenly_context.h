/* heavenly_context.h — user-space Vulkan (MoltenVK) context, без kexts/Xcode. */
#pragma once
#include <vulkan/vulkan.h>
#include <stdbool.h>

typedef struct {
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice device;
    VkQueue gfx_queue;
    uint32_t gfx_family;
    bool has_radeon610m;
} HeavenlyContext;

bool heavenly_init(HeavenlyContext *ctx);
void heavenly_destroy(HeavenlyContext *ctx);
void heavenly_print_info(const HeavenlyContext *ctx);
