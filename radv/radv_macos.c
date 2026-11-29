/* radv_macos.c — macOS-specific RADV hooks (stub). */
#include "radv_macos.h"
#include <stdio.h>

bool radv_macos_init(void) {
    fprintf(stderr, "radv_macos: init (stub)\n");
    return true;
}

void radv_macos_teardown(void) {
    fprintf(stderr, "radv_macos: teardown (stub)\n");
}

int radv_macos_open_device(uint32_t pci_dev, void **out_handle) {
    (void)pci_dev; (void)out_handle;
    fprintf(stderr, "radv_macos: open_device 0x%04x (stub)\n", pci_dev);
    return -1; /* not implemented */
}

void radv_macos_close_device(void *handle) { (void)handle; }

int radv_macos_submit_command_buffer(void *handle, const void *cs, size_t size) {
    (void)handle; (void)cs; (void)size;
    return -1;
}
