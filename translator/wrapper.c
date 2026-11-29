/* wrapper.c — C-обёртка над metal2vulkan для plugin. */
#include <stdlib.h>
#include <stdio.h>

/* metal2vulkan exposes: metal2vulkan::translate_sanitized_native(...) */
extern int metal2vulkan_translate(const char *in_air, const char *out_spv);

int heavenly_translate_shader(const char *in_air, const char *out_spv) {
    fprintf(stderr, "heavenly: translate %s -> %s\n", in_air, out_spv);
    return metal2vulkan_translate(in_air, out_spv);
}
