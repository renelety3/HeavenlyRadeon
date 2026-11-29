/* radv_macos.h вЂ” macOS-specific RADV hooks (AMD Radeon 610M). */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

bool radv_macos_init(void);
void radv_macos_teardown(void);
int  radv_macos_open_device(uint32_t pci_dev, void **out_handle);
void radv_macos_close_device(void *handle);
int  radv_macos_submit_command_buffer(void *handle, const void *cs, size_t size);

#ifdef __cplusplus
}
#endif
