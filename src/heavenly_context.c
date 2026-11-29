/* heavenly_context.c — user-space Vulkan (MoltenVK) context. */
#include "heavenly_context.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool heavenly_init(HeavenlyContext *ctx) {
    memset(ctx, 0, sizeof(*ctx));

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "HeavenlyRadeon",
        .applicationVersion = VK_MAKE_VERSION(0,1,0),
        .pEngineName = "HeavenlyRadeon",
        .engineVersion = VK_MAKE_VERSION(0,1,0),
        .apiVersion = VK_API_VERSION_1_2,
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
    };
    if (vkCreateInstance(&ici, NULL, &ctx->instance) != VK_SUCCESS) {
        fprintf(stderr, "heavenly: vkCreateInstance failed (MoltenVK installed?)\n");
        return false;
    }

    uint32_t n = 0;
    vkEnumeratePhysicalDevices(ctx->instance, &n, NULL);
    if (n == 0) { fprintf(stderr, "heavenly: no Vulkan devices\n"); return false; }
    VkPhysicalDevice *devs = calloc(n, sizeof(VkPhysicalDevice));
    vkEnumeratePhysicalDevices(ctx->instance, &n, devs);

    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devs[i], &p);
        printf("heavenly: GPU %u: %s (vendor 0x%04x)\n", i, p.deviceName, p.vendorID);
        if (p.vendorID == 0x1002) { /* AMD */
            ctx->phys = devs[i];
            ctx->has_radeon610m = true;
        }
    }
    if (!ctx->phys) ctx->phys = devs[0];

    /* graphics queue family */
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx->phys, &qn, NULL);
    VkQueueFamilyProperties *qs = calloc(qn, sizeof(VkQueueFamilyProperties));
    vkGetPhysicalDeviceQueueFamilyProperties(ctx->phys, &qn, qs);
    for (uint32_t i = 0; i < qn; i++) {
        if (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { ctx->gfx_family = i; break; }
    }
    free(qs); free(devs);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = ctx->gfx_family,
        .queueCount = 1,
        .pQueuePriorities = &prio,
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qci,
    };
    if (vkCreateDevice(ctx->phys, &dci, NULL, &ctx->device) != VK_SUCCESS) {
        fprintf(stderr, "heavenly: vkCreateDevice failed\n");
        return false;
    }
    vkGetDeviceQueue(ctx->device, ctx->gfx_family, 0, &ctx->gfx_queue);
    printf("heavenly: context ready (family %u)\n", ctx->gfx_family);
    return true;
}

void heavenly_destroy(HeavenlyContext *ctx) {
    if (ctx->device) vkDestroyDevice(ctx->device, NULL);
    if (ctx->instance) vkDestroyInstance(ctx->instance, NULL);
    memset(ctx, 0, sizeof(*ctx));
}

void heavenly_print_info(const HeavenlyContext *ctx) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(ctx->phys, &p);
    printf("Device: %s\n", p.deviceName);
    printf("Vendor: 0x%04x  Type: %d\n", p.vendorID, p.deviceType);
    printf("API: %u.%u.%u\n", VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion));
}
