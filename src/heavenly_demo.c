/* heavenly_demo — быстрый тест user-space контекста (без Xcode/kexts). */
#include "heavenly_context.h"
#include <stdio.h>

int main(void) {
    HeavenlyContext ctx;
    if (!heavenly_init(&ctx)) {
        fprintf(stderr, "FAILED: install MoltenVK (Vulkan SDK) first.\n");
        return 1;
    }
    heavenly_print_info(&ctx);
    heavenly_destroy(&ctx);
    printf("HeavenlyRadeon user-space OK.\n");
    return 0;
}
