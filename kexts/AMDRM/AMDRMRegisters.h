#ifndef AMDRMREGISTERS_H
#define AMDRMREGISTERS_H

/* Common AMDGPU register offsets (gfx10/RDNA2) */
#define mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32  0x024C
#define mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32  0x024D
#define mmMC_VM_FB_LOCATION_BASE                0x00B0
#define mmMC_VM_FB_LOCATION_TOP                 0x00B4
#define mmMC_VM_AGP_BASE                        0x00B8
#define mmSMU_MSG                               0x0080
#define mmSMU_PARAM                             0x0084
#define mmSMU_RESP                              0x0088
#define mmSMU_RESP_DATA                         0x008C
#define mmGFX_DOORBELL                          0x0090

/* PCI config */
#include <IOKit/pci/IOPCIDevice.h>

#endif /* AMDRMREGISTERS_H */
