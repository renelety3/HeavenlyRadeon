/* AMDRM.h
 *
 * Comprehensive IOKit kext for Radeon 610M (AMD gfx1036, PCI 1002:1681).
 *
 * Buildable on macOS 15 (Sequoia) with clang++ as a kext translation unit.
 * No 'super::' is used anywhere; explicit base-class calls (IOService::,
 * IOUserClient::, OSObject::) are used instead.
 *
 * Safe public IOKit headers only.
 */
#ifndef AMDRM_H
#define AMDRM_H

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>

#include <libkern/OSAtomic.h>
#include <libkern/OSByteOrder.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSBoolean.h>

#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifndef NULL
#define NULL nullptr
#endif

/* ----------------------------- PCI identity ----------------------------- */

#define AMD_VENDOR_ID            0x1002u   /* PCI vendor 1002 */
#define AMD_DEVICE_ID_610M       0x1681u   /* Radeon 610M, PCI 1002:1681 */
#define AMD_GPU_GFX1036          0x1681u   /* gfx1036 (RDNA2 iGPU) */
#define AMD_GFX10_3_IP_VERSION   0x1036u
#define AMD_GFX10_3_IP_MAJOR     10
#define AMD_GFX10_3_IP_MINOR     3
#define AMD_GFX10_3_IP_REVISION  6

/* PCI config-space offsets (standard PCI header) */
#define kPCIVendorIDOffset       0x00u
#define kPCIDeviceIDOffset       0x02u
#define kPCICommandOffset        0x04u
#define kPCIStatusOffset         0x06u
#define kPCIRevisionIDOffset     0x08u
#define kPCIClassCodeOffset      0x09u
#define kPCIHeaderTypeOffset     0x0Eu
#define kPCIBar0Offset           0x10u
#define kPCIBar1Offset           0x14u
#define kPCIBar2Offset           0x18u
#define kPCIInterruptLineOffset  0x3Cu
#define kPCIInterruptPinOffset   0x3Du

/* --------------------------- MMIO / register ---------------------------- */

/*
 * Register offsets below follow Linux amdgpu "gc_10_3_0" / SOC15 layout for
 * gfx1036. They are named symbols for real reads/writes; exact numeric values
 * should be re-verified against AMD hardware documentation before silicon use.
 * NOTE: this file is structurally compilable; it has not been validated on
 * real hardware here.
 */

/* GC / GRBM status */
#define mmGRBM_STATUS                 0x8010u
#define mmGRBM_STATUS2                0x8014u
#define mmGRBM_SOFT_RESET             0x8018u
#define mmGC_HW_ID0                   0x0004u
#define mmGC_HW_ID1                   0x0008u
#define mmGC_CONFIG                   0x000Cu
#define mmSCRATCH_REG0                0x0040u
#define mmSCRATCH_REG1                0x0044u
#define mmSCRATCH_REG2                0x0048u
#define mmSCRATCH_REG3                0x004Cu
#define mmSCRATCH_UMSK                0x0050u
#define mmSCRATCH_ADDR                0x0054u
#define mmRCC_CONFIG_MEMSIZE          0x0338u
#define mmRCC_FEATURES_CONTROL_MISC   0x033Cu

/* GRBM_STATUS idle bits */
#define kGRBM_STATUS_GUI_ACTIVE       (1u << 0)
#define kGRBM_STATUS_CP_BUSY          (1u << 8)
#define kGRBM_STATUS_CP_COHERENCY_BUSY (1u << 9)
#define kGRBM_STATUS_CP_FINAL_BUSY    (1u << 10)
#define kGRBM_STATUS_CMDFIFO_BUSY     (1u << 12)
#define kGRBM_STATUS_PFP_BUSY         (1u << 14)
#define kGRBM_STATUS_ME_BUSY          (1u << 15)
#define kGRBM_STATUS_MEQ_BUSY         (1u << 16)
#define kGRBM_STATUS_CB_BUSY          (1u << 18)
#define kGRBM_STATUS_DB_BUSY          (1u << 19)
#define kGRBM_IDLE_MASK               (kGRBM_STATUS_GUI_ACTIVE | kGRBM_STATUS_CP_BUSY | \
                                       kGRBM_STATUS_CP_COHERENCY_BUSY | kGRBM_STATUS_CP_FINAL_BUSY | \
                                       kGRBM_STATUS_CMDFIFO_BUSY | kGRBM_STATUS_PFP_BUSY | \
                                       kGRBM_STATUS_ME_BUSY | kGRBM_STATUS_MEQ_BUSY | \
                                       kGRBM_STATUS_CB_BUSY | kGRBM_STATUS_DB_BUSY)

/* CP / GFX ring registers (gfx10 CP) */
#define mmCP_RB0_BASE                 0x0D00u
#define mmCP_RB0_BASE_HI              0x0D01u
#define mmCP_RB0_CNTL                 0x0D02u
#define mmCP_RB0_RPTR_ADDR            0x0D03u
#define mmCP_RB0_RPTR_ADDR_HI         0x0D04u
#define mmCP_RB0_WPTR                 0x0D05u
#define mmCP_RB0_WPTR_HI              0x0D06u
#define mmCP_RB0_RPTR                 0x0D07u
#define mmCP_RB0_RPTR_HI              0x0D08u
#define mmCP_RB_VMID                  0x0D09u
#define mmCP_RB0_ACTIVE               0x0D0Au
#define mmCP_RB0_RPTR_WR               0x0D0Bu
#define mmCP_RB0_WPTR_POLL_ADDR_LO    0x0D0Cu
#define mmCP_RB0_WPTR_POLL_ADDR_HI    0x0D0Du
#define mmCP_RB0_WPTR_POLL_CNTL       0x0D0Eu
#define mmCP_RB_DOORBELL_RANGE_LO     0x0D10u
#define mmCP_RB_DOORBELL_RANGE_HI     0x0D11u
#define mmCP_RB_DOORBELL_CONTROL      0x0D12u
#define mmCP_RB0_DOORBELL             0x0D13u
#define mmCP_RB0_DOORBELL_OFFSET      0x0D14u
#define mmCP_RB_DOORBELL_OFFSET       0x0D14u
#define mmCP_RB_DOORBELL_CONTROL2     0x0D15u
#define mmCP_CPF_STATUS               0x0D20u
#define mmCP_CPG_STATUS               0x0D21u
#define mmCP_GFX_STATUS               0x0D22u
#define mmCP_GFX_RING_STATUS          0x0D23u

/* CP_RB0_CNTL bits */
#define kCP_RB0_CNTL_RB_BUFSZ_SHIFT   0
#define kCP_RB0_CNTL_RB_BLKSZ_SHIFT   8
#define kCP_RB0_CNTL_BUF_SWAP_SHIFT   16
#define kCP_RB0_CNTL_RB_PRIV          (1u << 23)
#define kCP_RB0_CNTL_RB_RPTR_WR_ENA   (1u << 24)
#define kCP_RB0_CNTL_RB_NO_UPDATE     (1u << 27)
#define kCP_RB0_CNTL_RB_MINI          (1u << 30)

/* ----------------------------- PM4 packets ------------------------------ */

#define kPM4Packet3Type               0xC0000000u
#define kPM4Packet3CountShift         16u
#define kPM4Packet3CountMask          0x3FFFu
#define kPM4Packet3OpMask             0xFFu

/* PM4 IT_OPCODE values (PKT3_*) */
#define PKT3_NOP                      0x10u
#define PKT3_INDIRECT_BUFFER          0x3Fu
#define PKT3_COPY_DATA                0x40u
#define PKT3_WRITE_DATA               0x37u
#define PKT3_EVENT_WRITE               0x46u
#define PKT3_EVENT_WRITE_EOP          0x47u
#define PKT3_RELEASE_MEM              0x49u
#define PKT3_SET_CONFIG_REG           0x68u
#define PKT3_SET_CONTEXT_REG          0x69u
#define PKT3_SET_SH_REG                0x76u
#define PKT3_SET_UCONFIG_REG          0x79u
#define PKT3_PFP_SYNC_ME              0x42u
#define PKT3_STRMOUT_BUFFER_UPDATE    0x34u

/* PKT3_INDIRECT_BUFFER fields */
#define kIB_BASE_LO_MASK              0xFFFFFFFFu
#define kIB_BASE_HI_MASK              0xFFu
#define kIB_SIZE_MASK                 0xFFFFFu
#define kIB_VMID_SHIFT                24u
#define kIB_VMID_MASK                 0xFu

/* PKT3_COPY_DATA source/dest select */
#define kCOPY_DATA_SRC_SEL_MEMORY     1u
#define kCOPY_DATA_SRC_SEL_IMM_DATA   2u
#define kCOPY_DATA_SRC_SEL_TC_L2      3u
#define kCOPY_DATA_SRC_SEL_GDS        4u
#define kCOPY_DATA_SRC_SEL_PRMT_ADDR  5u
#define kCOPY_DATA_DST_SEL_MEMORY     1u
#define kCOPY_DATA_DST_SEL_TC_L2      2u
#define kCOPY_DATA_DST_SEL_GDS        3u
#define kCOPY_DATA_DST_SEL_REG        4u
#define kCOPY_DATA_WR_CONFIRM         (1u << 20)
#define kCOPY_DATA_COUNT_SEL          (1u << 16)
#define kCOPY_DATA_ENGINE_PFP         (1u << 30)
#define kCOPY_DATA_ENGINE_ME          (0u << 30)

/* PKT3_WRITE_DATA destination select */
#define kWRITE_DATA_DST_SEL_MEMORY    5u
#define kWRITE_DATA_DST_SEL_REG       0u
#define kWRITE_DATA_DST_SEL_GDS       2u
#define kWRITE_DATA_DST_SEL_MEMORY_SYNC 5u
#define kWRITE_DATA_WR_CONFIRM        (1u << 20)
#define kWRITE_DATA_ENGINE_PFP        (1u << 30)
#define kWRITE_DATA_ENGINE_ME         (0u << 30)
#define kWRITE_DATA_CACHE_POLICY_STREAM (1u << 25)
#define kWRITE_DATA_CACHE_POLICY_BYPASS (2u << 25)

/* Fence event */
#define kFENCE_EVENT_TYPE             0x14u   /* bottom-of-pipe / fence */
#define kFENCE_WRITE_DATA             0xFFFFFFFFu

/* ----------------------------- Memory / GART ---------------------------- */

#define kPageSize                     4096u
#define kPageShift                    12u
#define kPageMask                     (kPageSize - 1u)
#define kMaxBOs                       1024u
#define kMaxFences                    256u
#define kRingBufferDefaultBytes       (256u * 1024u)  /* 256 KiB */
#define kRingBufferAlign              256u
#define kGartDefaultSize              (16u * 1024u * 1024u) /* 16 MiB */
#define kGartPageSize                 kPageSize
#define kMaxConnectors                8u

/* GTT/GART PTE flags (AMD) */
#define kGART_PTE_VALID               1ull
#define kGART_PTE_SYSTEM              (1ull << 1)
#define kGART_PTE_WRITEABLE           (1ull << 2)
#define kGART_PTE_READABLE            (1ull << 3)
#define kGART_PTE_SNOOPED             (1ull << 4)
#define kGART_PTE_CACHE_DISABLE       (1ull << 5)
#define kGART_PTE_ACCESS              (1ull << 6)
#define kGART_PTE_PRESENT             kGART_PTE_VALID

/* Memory controller / VM registers */
#define mmMC_VM_FB_LOCATION_BASE      0x00B0u
#define mmMC_VM_FB_LOCATION_TOP       0x00B4u
#define mmMC_VM_AGP_BASE              0x00B8u
#define mmMC_VM_AGP_TOP               0x00BCu
#define mmMC_VM_SYSTEM_APERTURE_LOW_ADDR   0x00C0u
#define mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR  0x00C4u
#define mmMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR 0x00C8u
#define mmMC_VM_FB_OFFSET             0x00CCu
#define mmMC_SHARED_VIRT_RESET_REQ    0x00D0u
#define mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32 0x024Cu
#define mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32 0x024Du
#define mmVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32 0x0250u
#define mmVM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32 0x0251u
#define mmVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32   0x0254u
#define mmVM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32   0x0255u
#define mmVM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR 0x0258u
#define mmVM_CONTEXT0_CNTL              0x025Cu
#define mmVM_CONTEXT0_CNTL2             0x0260u
#define mmVM_L2_CNTL                   0x0280u
#define mmVM_L2_CNTL2                  0x0284u
#define mmVM_L2_CNTL3                  0x0288u
#define mmVM_INVALIDATE_ENG0_REQ       0x0290u
#define mmVM_INVALIDATE_ENG0_ACK       0x0294u
#define mmVM_INVALIDATE_ENG0_ADDR_RANGE_LO32 0x0298u
#define mmVM_INVALIDATE_ENG0_ADDR_RANGE_HI32 0x029Cu

/* VM_CONTEXT0_CNTL bits */
#define kVM_CONTEXT0_ENABLE             1u
#define kVM_CONTEXT0_PAGE_TABLE_DEPTH   (1u << 1)
#define kVM_CONTEXT0_RANGE_PROTECTION   (1u << 4)
#define kVM_CONTEXT0_BLOCK_CONTEXT_RESET (1u << 5)

/* ------------------------------- PSP ------------------------------------ */

/* PSP registers (SOC15 MP0) */
#define mmMP0_SMN_C2PMSG_28           0x004E0u
#define mmMP0_SMN_C2PMSG_29           0x004E4u
#define mmMP0_SMN_C2PMSG_33           0x004E8u
#define mmMP0_SMN_C2PMSG_35           0x004ECu
#define mmMP0_SMN_C2PMSG_81           0x00504u
#define kPSP_C2PMSG_FENCE             mmMP0_SMN_C2PMSG_28
#define kPSP_C2PMSG_RESPONSE          mmMP0_SMN_C2PMSG_29
#define kPSP_C2PMSG_ARG0              mmMP0_SMN_C2PMSG_33
#define kPSP_C2PMSG_ARG1              mmMP0_SMN_C2PMSG_35
#define kPSP_C2PMSG_CMD               mmMP0_SMN_C2PMSG_81
#define kPSP_FENCE_READY              0x1u

/* PSP firmware names (Radeon 610M / gfx1036; Linux amdgpu names) */
#define kPSPFirmwareASD         "psp_asd.bin"
#define kPSPFirmwareTA          "psp_ta.bin"
#define kPSPFirmwareRL                 "psp_rl.bin"
#define kPSPFirmwareSOS                 "psp_sos.bin"
#define kPSPFirmwareTOS                 "psp_tos.bin"
#define kPSPFirmwareKDB                 "psp_kdb.bin"
#define kPSPFirmwareSPL                 "psp_spl.bin"
#define kPSPFirmwareSysDrv             "psp_sysdrv.bin"
#define kPSPFirmwareSocDrv             "psp_soc_drv.bin"
#define kPSPFirmwareSecDbg             "psp_sec_dbg.bin"

/* GFX/RLC firmware names (gfx1036 RDNA2) */
#define kGFXFirmwarePFP                 "gfx_pfp.bin"
#define kGFXFirmwareME                 "gfx_me.bin"
#define kGFXFirmwareMEC                 "gfx_mec.bin"
#define kGFXFirmwareMEC2                "gfx_mec2.bin"
#define kGFXFirmwareCE                 "gfx_ce.bin"
#define kGFXFirmwareRLC                 "gfx_rlc.bin"
#define kGFXFirmwareIMU                 "gfx_imu.bin"
#define kGFXFirmwareRLCV                 "gfx_rlcv.bin"
#define kGFXFirmwareSMU                 "smu_13_0_0.bin"
#define kSDMAFirmware                  "sdma_5_2_0.bin"
#define kVCNFirmware                   "vcn_3_1_0.bin"
#define kDMCUBFirmware                 "dmcub_1_0_0.bin"

/* ------------------------------- SMU ------------------------------------ */

/* SMU registers (SOC15 MP1). Stub uses these names; not run on hardware. */
#define mmMP1_C2PMSG_64               0x0290u
#define mmMP1_C2PMSG_65               0x0294u
#define mmMP1_C2PMSG_66               0x0298u
#define mmMP1_C2PMSG_67               0x029Cu
#define mmMP1_C2PMSG_68               0x02A0u
#define mmMP1_C2PMSG_69               0x02A4u
#define mmMP1_C2PMSG_70               0x02A8u
#define mmMP1_C2PMSG_90               0x02B0u
#define mmMP1_C2PMSG_98               0x02B8u
#define kSMU_RESP_OK                  1u
#define kSMU_RESP_BUSY                0u
#define kSMU_RESP_REJECTED            0xFFu
#define kSMU_RESP_UNKNOWN_CMD         0xFEu

/* SMU messages (stub names) */
#define kSMU_MSG_Test                  1u
#define kSMU_MSG_GetSmuVersion         2u
#define kSMU_MSG_GetDriverIfVersion   3u
#define kSMU_MSG_SetDriverDramAddrHigh 4u
#define kSMU_MSG_SetDriverDramAddrLow  5u
#define kSMU_MSG_SetToolsDramAddrHigh  6u
#define kSMU_MSG_SetToolsDramAddrLow   7u
#define kSMU_MSG_TransferTableDram2Smu 8u
#define kSMU_MSG_TransferTableSmu2Dram 9u
#define kSMU_MSG_PowerUpGfx            10u
#define kSMU_MSG_PowerDownGfx          11u
#define kSMU_MSG_GetCurrentClock       12u

/* ------------------------------- DCN ------------------------------------ */

enum AMDRMConnectorType : uint32_t {
    kAMDRMConnectorNone     = 0,
    kAMDRMConnectorVGA      = 1,
    kAMDRMConnectorDVI      = 2,
    kAMDRMConnectorHDMI     = 3,
    kAMDRMConnectorDP       = 4,
    kAMDRMConnectorEDP      = 5,
    kAMDRMConnectorLVDS     = 6,
    kAMDRMConnectorDSI      = 7,
    kAMDRMConnectorUSBC     = 8,
};

enum AMDRMConnectorStatus : uint32_t {
    kAMDRMConnectorDisconnected = 0,
    kAMDRMConnectorConnected    = 1,
    kAMDRMConnectorUnknown      = 2,
};

struct AMDRMConnector {
    uint32_t           index;
    AMDRMConnectorType type;
    AMDRMConnectorStatus status;
    bool               enabled;
    bool               hasAudio;
    bool               hpd;          /* hot-plug detect */
    uint32_t           hpdPin;
    uint32_t           ddcLine;
    char               name[32];
    uint32_t           reserved[4];
};

/* ------------------------------- BO / GEM ------------------------------- */

enum AMDRMBOFlags : uint32_t {
    kAMDRMBOCpuVisible   = 1u << 0,
    kAMDRMBOGpuVisible   = 1u << 1,
    kAMDRMBOPinned       = 1u << 2,
    kAMDRMBOWriteable    = 1u << 3,
    kAMDRMBOCacheable    = 1u << 4,
    kAMDRMBOCoherent     = 1u << 5,
    kAMDRMBOContiguous   = 1u << 6,
    kAMDRMBOShareable    = 1u << 7,
    kAMDRMBORing         = 1u << 8,
    kAMDRMBOFence        = 1u << 9,
    kAMDRMBOGART         = 1u << 10,
};

struct AMDRMBufferObject {
    uint64_t          handle;       /* GEM-like handle */
    uint64_t          size;         /* byte size (page aligned) */
    uint64_t          cpuAddr;      /* kernel virtual address */
    uint64_t          physAddr;     /* physical address (system memory) */
    uint64_t          gpuAddr;      /* GPU VA in GART/GTT */
    uint32_t          flags;        /* AMDRMBOFlags */
    uint32_t          refcount;
    bool              pinned;
    bool              mapped;
    bool              inUse;
    IOBufferMemoryDescriptor *mem;   /* backing descriptor */
    IOMemoryMap               *map;  /* optional user map */
    uint32_t          gartPages;
    uint32_t          reserved;
};

/* ------------------------------ Fence ----------------------------------- */

enum AMDRMFenceType : uint32_t {
    kAMDRMFenceTypeWriteData = 0,
    kAMDRMFenceTypeEventWrite = 1,
    kAMDRMFenceTypeCopyData = 2,
};

struct AMDRMFenceInfo {
    uint64_t fenceAddr;   /* GPU-visible address to poll */
    uint64_t value;       /* value written on signal */
    uint64_t completed;   /* last observed value */
    uint32_t type;        /* AMDRMFenceType */
    uint32_t signaled;
    uint32_t timeoutMs;
    uint32_t reserved;
};

/* Real fence: IOLock-backed semaphore; signal/wait. */
class AMDRMFence {
public:
    AMDRMFence();
    ~AMDRMFence();

    bool init(uint64_t addr = 0, uint64_t value = 0);
    void destroy();

    /* Signal completion; wake all waiters. */
    void signal(uint64_t completedValue);
    void signal();

    /* Wait for signal. timeoutMs=0 means wait indefinitely. Returns true if signaled. */
    bool wait(uint64_t timeoutMs = 0);

    /* Wait until GPU-visible memory at addr reaches value (poll + semaphore). */
    bool waitMemory(uint64_t timeoutMs = 1000);

    bool isSignaled() const;
    uint64_t completedValue() const;
    uint64_t address() const;
    uint64_t value() const;

    void setAddress(uint64_t addr);
    void setValue(uint64_t value);

    /* Check GPU memory and signal if reached. */
    bool checkMemory();

private:
    IOLock   *m_lock;
    void     *m_event;
    bool      m_signaled;
    uint64_t  m_completed;
    uint64_t  m_addr;
    uint64_t  m_value;
    uint32_t  m_waiters;
    volatile uint32_t *m_mem;   /* GPU-visible 32-bit signal location */
};

/* --------------------------- PM4 packet builder -------------------------- */

class PM4PacketBuilder {
public:
    PM4PacketBuilder();
    ~PM4PacketBuilder();

    bool begin(uint8_t opcode, uint16_t count);
    bool arg(uint32_t value);
    bool arg64(uint64_t value);
    bool end(uint32_t *out, uint32_t *outCount) const;

    /* Build packets into a caller-provided dword buffer. Returns dword count or 0. */
    static uint32_t buildNOP(uint32_t *buf, uint32_t nopDWORDs);
    static uint32_t buildWriteData(uint32_t *buf,
                                   uint64_t dstAddr,
                                   const uint32_t *data,
                                   uint32_t dataDWORDs,
                                   uint32_t dstSel = kWRITE_DATA_DST_SEL_MEMORY,
                                   bool wrConfirm = true);
    static uint32_t buildCopyData(uint32_t *buf,
                                  uint64_t srcAddr,
                                  uint64_t dstAddr,
                                  bool srcImmediate = false,
                                  bool wrConfirm = true);
    static uint32_t buildIndirectBuffer(uint32_t *buf,
                                        uint64_t ibAddr,
                                        uint32_t ibSizeDWORDs,
                                        uint32_t vmid = 0);

    uint32_t *data();
    uint32_t  count() const;

private:
    uint32_t *m_buf;
    uint32_t  m_capacity;
    uint32_t  m_count;
    bool      m_inPacket;
};

/* Inline PM4 helpers */
inline uint32_t pm4Packet3(uint8_t opcode, uint16_t count) {
    return kPM4Packet3Type |
           ((uint32_t)(count & kPM4Packet3CountMask) << kPM4Packet3CountShift) |
           ((uint32_t)opcode & kPM4Packet3OpMask);
}

/* ------------------------------ GFX ring -------------------------------- */

struct AMDRMGFXRing {
    IOBufferMemoryDescriptor *ringMem;      /* ring backing */
    void     *ringVirt;                     /* CPU pointer */
    uint64_t  ringPhys;                     /* physical address */
    uint64_t  ringGPUAddr;                  /* GPU VA */
    uint32_t  ringBytes;                    /* total size in bytes */
    uint32_t  ringDWORDs;                   /* total size in dwords */
    uint32_t  ringMask;                     /* ringDWORDs - 1 */
    uint32_t  wptr;                         /* write pointer in dwords */
    uint32_t  rptr;                         /* read pointer in dwords */
    uint32_t  rptrHi;
    uint32_t  wptrHi;
    uint32_t  vmid;
    uint32_t  doorbellOffset;
    bool      active;
    bool      initialized;

    /* rptr shadow in system memory (CP_RB0_RPTR_ADDR target) */
    IOBufferMemoryDescriptor *rptrMem;
    volatile uint32_t *rptrShadow;
    uint64_t  rptrShadowPhys;
    uint64_t  rptrShadowGPUAddr;

    /* fence scratch in system memory */
    IOBufferMemoryDescriptor *fenceMem;
    volatile uint32_t *fenceVirt;
    uint64_t  fencePhys;
    uint64_t  fenceGPUAddr;
    uint32_t  fenceSeqno;
};

/* ------------------------------ User client ----------------------------- */

enum AMDRMSelector : uint32_t {
    kAMDRMSelectorAllocBO   = 0,
    kAMDRMSelectorFreeBO    = 1,
    kAMDRMSelectorMapBO     = 2,
    kAMDRMSelectorSubmitIB  = 3,
    kAMDRMSelectorWaitFence = 4,
    kAMDRMSelectorGetInfo   = 5,
};

/* clientMemoryForType types */
enum AMDRMMemoryType : uint32_t {
    kAMDRMMemoryTypeBO        = 1,
    kAMDRMMemoryTypeRing      = 2,
    kAMDRMMemoryTypeGART      = 3,
    kAMDRMMemoryTypeFence     = 4,
    kAMDRMMemoryTypeMMIO      = 5,
};

struct AMDRMInfo {
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t revisionID;
    uint32_t gfxIPMajor;
    uint32_t gfxIPMinor;
    uint32_t gfxIPRevision;
    uint32_t gfxIPVersion;
    uint32_t isIGPU;
    uint32_t hasVRAM;
    uint32_t reserved0;
    uint64_t vramSize;      /* 0 for iGPU */
    uint64_t gttSize;
    uint64_t gartSize;
    uint64_t mmioSize;
    uint64_t ringGPUAddr;
    uint64_t ringPhys;
    uint32_t ringSizeBytes;
    uint32_t ringDWORDs;
    uint32_t ringWptr;
    uint32_t ringRptr;
    uint32_t numBO;
    uint32_t numConnectors;
    uint32_t pspReady;
    uint32_t smuReady;
    uint32_t dcnReady;
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t reserved3;
};

struct AMDRMBODesc {
    uint64_t handle;
    uint64_t size;
    uint64_t gpuAddr;
    uint64_t cpuAddr;
    uint64_t physAddr;
    uint32_t flags;
    uint32_t reserved;
};

struct AMDRMSubmitIB {
    uint64_t ibGPUAddr;     /* GPU VA of indirect buffer */
    uint32_t ibSizeDWORDs;  /* size in dwords */
    uint32_t vmid;          /* VMID (usually 0) */
    uint64_t fenceAddr;     /* GPU VA to write fence to; 0 = no fence */
    uint32_t fenceValue;    /* value to write on completion */
    uint32_t reserved;
};

struct AMDRMWaitFence {
    uint64_t fenceAddr;     /* GPU VA; 0 = use last submitted fence */
    uint64_t value;         /* value to wait for */
    uint32_t timeoutMs;     /* 0 = infinite */
    uint32_t reserved;
    uint64_t completed;     /* out: observed value */
    uint32_t signaled;      /* out */
    uint32_t reserved2;
};

/* -------------------------------- AMDRM --------------------------------- */

class AMDRMUserClient;

class AMDRM : public IOService {
    OSDeclareDefaultStructors(AMDRM)

public:
    /* IOService */
    virtual bool     init(OSDictionary *properties = nullptr) override;
    virtual void     free() override;
    virtual bool     start(IOService *provider) override;
    virtual void     stop(IOService *provider) override;
    virtual bool     terminate(IOOptionBits options = 0) override;
    virtual IOReturn newUserClient(task_t owningTask,
                                   void *securityID,
                                   UInt32 type,
                                   OSDictionary *properties,
                                   IOUserClient **handler) override;

    /* ---- PCI ---- */
    bool initPCI(IOPCIDevice *provider);
    void teardownPCI();
    bool mapBAR0();
    void unmapBAR0();

    /* ---- register read/write (MMIO BAR0) ---- */
    uint32_t rreg(uint32_t offset) const;
    void     wreg(uint32_t offset, uint32_t value);
    uint64_t rreg64(uint32_t offset) const;
    void     wreg64(uint32_t offset, uint64_t value);
    uint32_t rregFence(uint32_t offset) const { return rreg(offset); }

    /* ---- GPU identification ---- */
    bool identifyGPU();
    uint16_t readVendorID() const;
    uint16_t readDeviceID() const;
    uint8_t  readRevisionID() const;
    bool     isAMD() const;
    bool     isRadeon610M() const;
    uint32_t gpuID() const;

    /* ---- memory controller (iGPU: GTT system memory, no VRAM) ---- */
    bool memInit();
    bool memInitIGPU();
    void memShutdown();
    bool gartSetup();
    void gartTeardown();
    bool gartInsert(uint64_t gpuAddr, uint64_t physAddr, uint32_t pages);
    bool gartRemove(uint64_t gpuAddr, uint32_t pages);
    uint64_t gartAllocVA(uint64_t size);
    void gartFlush();
    bool hasVRAM() const { return m_hasVRAM; }
    uint64_t vramSize() const { return m_vramSize; }
    uint64_t gttSize() const { return m_gttSize; }
    uint64_t gartSize() const { return m_gartSize; }

    /* ---- PSP ---- */
    bool pspInit();
    void pspShutdown();
    bool pspLoadFirmware(const char *name, const void *data, size_t size); /* stub */
    bool pspLoadFirmwareStub(const char *name);                            /* stub (names) */
    bool pspIsReady() const { return m_pspReady; }

    /* ---- SMU ---- */
    bool smuInit();
    void smuShutdown();
    bool smuSendMessage(uint32_t msg, uint32_t arg, uint32_t *resp);       /* stub */
    bool smuSendMessageStub(uint32_t msg, uint32_t arg, uint32_t *resp);   /* stub */
    bool smuIsReady() const { return m_smuReady; }

    /* ---- DCN display ---- */
    bool dcnInit();
    void dcnShutdown();
    bool dcnDetectConnectors();                                            /* stub */
    uint32_t connectorCount() const { return m_connectorCount; }
    const AMDRMConnector *connector(uint32_t i) const;

    /* ---- GFX ring (REAL) ---- */
    bool gfxRingInit();
    void gfxRingShutdown();
    bool ringInit(uint32_t ringBytes = kRingBufferDefaultBytes, uint32_t vmid = 0);
    void ringShutdown();

    uint32_t ringReadRptr() const;
    uint32_t ringReadWptr() const;
    uint32_t ringReadRptrShadow() const;
    void     ringWriteWptr(uint32_t wptr);
    void     ringWriteWptr64(uint64_t wptr);
    uint32_t ringUsed() const;
    uint32_t ringFree() const;

    bool ringReserve(uint32_t dwords);
    void ringWrite(uint32_t value);
    void ringWrite64(uint64_t value);
    void ringAdvance();                     /* advance + kick CP */
    void ringAdvanceDWORDs(uint32_t dwords);
    bool ringIdle() const;
    bool waitRingIdle(uint64_t timeoutMs = 1000);   /* idle wait */
    bool ringIsIdle() const { return ringIdle(); }

    /* submit an indirect buffer on GFX ring; returns kIOReturnSuccess */
    IOReturn submitIB(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs, uint32_t vmid = 0);
    IOReturn submitIB(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs, uint32_t vmid,
                      uint64_t fenceAddr, uint32_t fenceValue);
    IOReturn submitIBWithFence(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs,
                               uint32_t vmid, AMDRMFence *fence);

    /* ---- command submission (PM4) ---- */
    IOReturn emitPacket(uint8_t opcode, uint16_t count);   /* begin; then ringWrite args; then ringAdvance */
    IOReturn emitNOP(uint32_t nopDWORDs = 1);
    IOReturn emitWriteData(uint64_t dstAddr, uint32_t value);
    IOReturn emitWriteData(uint64_t dstAddr, const uint32_t *data, uint32_t dwords);
    IOReturn emitCopyData(uint64_t srcAddr, uint64_t dstAddr, bool srcImmediate = false);
    IOReturn emitCopyDataImmediate(uint32_t imm, uint64_t dstAddr);
    IOReturn emitIndirectBuffer(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs, uint32_t vmid = 0);

    /* ---- fence (REAL) ---- */
    AMDRMFence *createFence();
    void destroyFence(AMDRMFence *fence);
    bool emitFence(uint64_t fenceAddr, uint32_t fenceValue);   /* WRITE_DATA fence on ring */
    bool signalFence(AMDRMFence *fence, uint64_t completedValue = 0);
    bool waitFence(AMDRMFence *fence, uint64_t timeoutMs = 0);
    bool waitFenceAddress(uint64_t fenceAddr, uint32_t value, uint64_t timeoutMs = 1000);
    void checkFences();
    uint32_t lastFenceSeqno() const { return m_fenceSeqno; }

    /* ---- GEM-like buffer object ---- */
    IOReturn allocBO(uint64_t size, uint32_t flags, AMDRMBufferObject *out);
    IOReturn freeBO(uint64_t handle);
    IOReturn mapBO(uint64_t handle, IOMemoryDescriptor **memory, uint64_t *cpuAddr, uint64_t *size);
    IOReturn unmapBO(uint64_t handle);
    IOReturn retainBO(uint64_t handle);
    IOReturn releaseBO(uint64_t handle);
    AMDRMBufferObject *findBO(uint64_t handle);
    uint32_t boCount() const { return m_boCount; }

    /* ---- work loop + command gate ---- */
    IOWorkLoop   *workLoop() const { return m_workLoop; }
    IOCommandGate *commandGate() const { return m_commandGate; }
    IOReturn runGated(IOCommandGate::Action action, void *arg0 = nullptr,
                      void *arg1 = nullptr, void *arg2 = nullptr, void *arg3 = nullptr);

    /* command gate actions (real) */
    static IOReturn gatedSubmitIB(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedAllocBO(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedFreeBO(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedWaitFence(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedGetInfo(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);

    /* ---- interrupt ---- */
    static void interruptHandler(OSObject *owner, IOInterruptEventSource *sender, int count);

    /* ---- info ---- */
    void fillInfo(AMDRMInfo *info) const;
    IOReturn getInfo(AMDRMInfo *info) const;

    /* ---- user client hooks ---- */
    IOReturn ucAllocBO(task_t task, uint64_t size, uint32_t flags, AMDRMBODesc *out);
    IOReturn ucFreeBO(uint64_t handle);
    IOReturn ucMapBO(uint64_t handle, IOMemoryDescriptor **memory, uint64_t *cpuAddr, uint64_t *size);
    IOReturn ucSubmitIB(const AMDRMSubmitIB *submit);
    IOReturn ucWaitFence(AMDRMWaitFence *wf);
    IOReturn ucGetInfo(AMDRMInfo *info);

    /* PCI */
    IOPCIDevice *pciDevice() const { return m_pci; }

protected:
    /* PCI / MMIO */
    IOPCIDevice  *m_pci;
    IOMemoryMap  *m_mmioMap;
    volatile uint8_t *m_mmio;
    uint64_t      m_mmioSize;
    uint16_t      m_vendorID;
    uint16_t      m_deviceID;
    uint8_t       m_revisionID;
    uint32_t      m_gpuID;
    uint32_t      m_gfxIPMajor;
    uint32_t      m_gfxIPMinor;
    uint32_t      m_gfxIPRevision;
    bool          m_isIGPU;
    bool          m_hasVRAM;
    uint64_t      m_vramSize;
    uint64_t      m_gttSize;
    uint64_t      m_gartSize;

    /* GART / GTT (system memory) */
    IOBufferMemoryDescriptor *m_gartMem;
    uint64_t   *m_gartTable;
    uint64_t    m_gartPhys;
    uint64_t    m_gartGPUAddr;
    uint64_t    m_gartVA;
    uint64_t    m_gartNextVA;
    uint32_t    m_gartEntries;
    bool        m_gartReady;

    /* ring */
    AMDRMGFXRing m_ring;

    /* BO table */
    AMDRMBufferObject m_bos[kMaxBOs];
    uint32_t m_boCount;
    uint64_t m_nextBOHandle;

    /* fences */
    AMDRMFence *m_fences[kMaxFences];
    uint32_t m_fenceCount;
    uint32_t m_fenceSeqno;
    uint64_t m_lastFenceAddr;
    uint32_t m_lastFenceValue;

    /* PSP/SMU/DCN */
    bool m_pspReady;
    bool m_smuReady;
    bool m_dcnReady;
    AMDRMConnector m_connectors[kMaxConnectors];
    uint32_t m_connectorCount;

    /* work loop */
    IOWorkLoop   *m_workLoop;
    IOCommandGate *m_commandGate;
    IOInterruptEventSource *m_interrupt;

    /* locks */
    IOLock *m_lock;        /* BO table */
    IOLock *m_ringLock;    /* ring */
    IOLock *m_fenceLock;   /* fences */

    /* state */
    bool m_started;
    bool m_terminated;
    bool m_pciOpened;

private:
    friend class AMDRMUserClient;
};

/* ------------------------------ User client ----------------------------- */

class AMDRMUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AMDRMUserClient)

public:
    virtual bool initWithTask(task_t owningTask,
                              void *securityID,
                              UInt32 type,
                              OSDictionary *properties = nullptr) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn clientClose() override;
    virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
    virtual IOReturn externalMethod(UInt32 selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch,
                                    OSObject *target,
                                    void *reference) override;

    /* real externalMethod selectors */
    IOReturn externalAllocBO(IOExternalMethodArguments *args);
    IOReturn externalFreeBO(IOExternalMethodArguments *args);
    IOReturn externalMapBO(IOExternalMethodArguments *args);
    IOReturn externalSubmitIB(IOExternalMethodArguments *args);
    IOReturn externalWaitFence(IOExternalMethodArguments *args);
    IOReturn externalGetInfo(IOExternalMethodArguments *args);

protected:
    AMDRM *m_driver;
    task_t m_task;
    uint32_t m_type;
    bool m_closed;
    uint64_t m_lastBOHandle;
    uint32_t m_lastMemoryType;
};

#endif /* AMDRM_H */
