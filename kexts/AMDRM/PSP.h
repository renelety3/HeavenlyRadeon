/* PSP.h
 *
 * AMD PSP (Platform Security Processor) bring-up for HeavenlyRadeon AMDRM kext.
 *
 * Target: AMD Radeon 610M, gfx1036 (RDNA2 iGPU, PCI 1002:1681).
 *
 * This header pulls in AMDRM.h and adds PSP-specific symbols named so it can
 * be mixed safely; shared names are #ifndef-guarded. Register
 * names are realistic Linux-amdgpu style names for gfx1036 MP0 / SMN; numeric
 * offsets follow the same conventions used by AMDRM.h and are marked as needing
 * silicon verification. Everything is stub-safe: no MMIO access happens unless
 * a non-null mapped base is supplied, all waits are bounded, and every entry
 * point returns a status instead of asserting.
 *
 * Buildable kext C++ (C++17), no exceptions, no RTTI, no `super-call`,
 * no IOLock-Create (IOLockAlloc), no extra barrier API (uses
 * __sync_synchronize), IOBufferMemoryDescriptor::getBytesNoCopy() (never
 * raw-address access on IOBufferMemoryDescriptor).
 */
#ifndef AMDRM_PSP_H
#define AMDRM_PSP_H

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>

#include <libkern/OSAtomic.h>
#include <libkern/OSByteOrder.h>
#include <libkern/c++/OSObject.h>

#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifndef NULL
#define NULL nullptr
#endif

/* Pull in AMDRM.h first so shared register/firmware names are already defined
 * (AMDRM.h defines them unconditionally); our additions below are
 * #ifndef-guarded. Include order safe. */
#include "AMDRM.h"

/* Forward declaration kept for clarity (AMDRM.h also declares it). */
class AMDRM;

/* ======================================================================= */
/* PSP register offsets (gfx1036, MP0 / SMN mailbox).                       */
/*                                                                         */
/* Realistic names mirroring Linux amdgpu `mp_*_sh_mask.h` / soc15 MP0.    */
/* Values share the convention already used in AMDRM.h (flattened MP0 base, */
/* 4-byte spacing). Guarded so they may coexist with AMDRM.h definitions.   */
/* ======================================================================= */

/* C2PMSG mailbox registers. Names/values match AMDRM.h where it defines them. */
#ifndef mmMP0_SMN_C2PMSG_28
#define mmMP0_SMN_C2PMSG_28            0x004E0u   /* kPSP_C2PMSG_FENCE    */
#endif
#ifndef mmMP0_SMN_C2PMSG_29
#define mmMP0_SMN_C2PMSG_29            0x004E4u   /* kPSP_C2PMSG_RESPONSE */
#endif
#ifndef mmMP0_SMN_C2PMSG_33
#define mmMP0_SMN_C2PMSG_33            0x004E8u   /* kPSP_C2PMSG_ARG0     */
#endif
#ifndef mmMP0_SMN_C2PMSG_35
#define mmMP0_SMN_C2PMSG_35            0x004ECu   /* kPSP_C2PMSG_ARG1     */
#endif
#ifndef mmMP0_SMN_C2PMSG_66
#define mmMP0_SMN_C2PMSG_66            0x00508u   /* PSP ring base lo     */
#endif
#ifndef mmMP0_SMN_C2PMSG_67
#define mmMP0_SMN_C2PMSG_67            0x0050Cu   /* PSP ring base hi     */
#endif
#ifndef mmMP0_SMN_C2PMSG_68
#define mmMP0_SMN_C2PMSG_68            0x00510u   /* PSP ring size        */
#endif
#ifndef mmMP0_SMN_C2PMSG_69
#define mmMP0_SMN_C2PMSG_69            0x00514u
#endif
#ifndef mmMP0_SMN_C2PMSG_70
#define mmMP0_SMN_C2PMSG_70            0x00518u   /* PSP ring WPTR        */
#endif
#ifndef mmMP0_SMN_C2PMSG_71
#define mmMP0_SMN_C2PMSG_71            0x0051Cu   /* PSP ring RPTR        */
#endif
#ifndef mmMP0_SMN_C2PMSG_80
#define mmMP0_SMN_C2PMSG_80            0x00520u
#endif
#ifndef mmMP0_SMN_C2PMSG_81
#define mmMP0_SMN_C2PMSG_81            0x00504u   /* kPSP_C2PMSG_CMD      */
#endif
#ifndef mmMP0_SMN_C2PMSG_82
#define mmMP0_SMN_C2PMSG_82            0x00524u
#endif
#ifndef mmMP0_SMN_C2PMSG_83
#define mmMP0_SMN_C2PMSG_83            0x00528u
#endif
#ifndef mmMP0_SMN_C2PMSG_90
#define mmMP0_SMN_C2PMSG_90            0x0052Cu
#endif
#ifndef mmMP0_SMN_C2PMSG_98
#define mmMP0_SMN_C2PMSG_98            0x00530u
#endif

/* PSP mailbox reset / status register (realistic MP0 names). */
#ifndef mmMP0_SMN_RSMU_CMD
#define mmMP0_SMN_RSMU_CMD             0x004B8u
#endif
#ifndef mmMP0_SMN_RSMU_DATA
#define mmMP0_SMN_RSMU_DATA            0x004BCu
#endif
#ifndef mmMP0_SMN_RSMU_STATUS
#define mmMP0_SMN_RSMU_STATUS          0x004C0u
#endif

/* kPSP_* aliases matching AMDRM.h naming (guarded). */
#ifndef kPSP_C2PMSG_FENCE
#define kPSP_C2PMSG_FENCE              mmMP0_SMN_C2PMSG_28
#endif
#ifndef kPSP_C2PMSG_RESPONSE
#define kPSP_C2PMSG_RESPONSE           mmMP0_SMN_C2PMSG_29
#endif
#ifndef kPSP_C2PMSG_ARG0
#define kPSP_C2PMSG_ARG0               mmMP0_SMN_C2PMSG_33
#endif
#ifndef kPSP_C2PMSG_ARG1
#define kPSP_C2PMSG_ARG1               mmMP0_SMN_C2PMSG_35
#endif
#ifndef kPSP_C2PMSG_CMD
#define kPSP_C2PMSG_CMD                mmMP0_SMN_C2PMSG_81
#endif
#ifndef kPSP_FENCE_READY
#define kPSP_FENCE_READY               0x1u
#endif

/* PSP ring register aliases (PSP km-ring; realistic names, stub-safe). */
#define kPSP_RING_BASE_LO_REG          mmMP0_SMN_C2PMSG_66
#define kPSP_RING_BASE_HI_REG          mmMP0_SMN_C2PMSG_67
#define kPSP_RING_SIZE_REG             mmMP0_SMN_C2PMSG_68
#define kPSP_RING_WPTR_REG             mmMP0_SMN_C2PMSG_70
#define kPSP_RING_RPTR_REG             mmMP0_SMN_C2PMSG_71
#define kPSP_RING_CMD_REG              kPSP_C2PMSG_CMD

/* PSP ready bit in kPSP_C2PMSG_RESPONSE. */
#define kPSP_READY_MASK                0x1u
#define kPSP_RESPONSE_OK               0x1u

/* ======================================================================= */
/* PSP firmware names (gfx1036, Linux amdgpu style; match AMDRM.h).         */
/* ======================================================================= */

#ifndef kPSPFirmwareASD
#define kPSPFirmwareASD                "psp_asd.bin"
#endif
#ifndef kPSPFirmwareTA
#define kPSPFirmwareTA                 "psp_ta.bin"
#endif
#ifndef kPSPFirmwareRL
#define kPSPFirmwareRL                 "psp_rl.bin"
#endif
#ifndef kPSPFirmwareSOS
#define kPSPFirmwareSOS                "psp_sos.bin"
#endif
#ifndef kPSPFirmwareTOS
#define kPSPFirmwareTOS                "psp_tos.bin"
#endif
#ifndef kPSPFirmwareKDB
#define kPSPFirmwareKDB                "psp_kdb.bin"
#endif
#ifndef kPSPFirmwareSPL
#define kPSPFirmwareSPL                "psp_spl.bin"
#endif
#ifndef kPSPFirmwareSysDrv
#define kPSPFirmwareSysDrv             "psp_sysdrv.bin"
#endif
#ifndef kPSPFirmwareSocDrv
#define kPSPFirmwareSocDrv             "psp_soc_drv.bin"
#endif
#ifndef kPSPFirmwareSecDbg
#define kPSPFirmwareSecDbg             "psp_sec_dbg.bin"
#endif

/* gfx1036 GFX/RLC/SMU/SDMA/VCN/DMCUB firmware names (match AMDRM.h). */
#ifndef kGFXFirmwarePFP
#define kGFXFirmwarePFP                "gfx_pfp.bin"
#endif
#ifndef kGFXFirmwareME
#define kGFXFirmwareME                 "gfx_me.bin"
#endif
#ifndef kGFXFirmwareMEC
#define kGFXFirmwareMEC                "gfx_mec.bin"
#endif
#ifndef kGFXFirmwareMEC2
#define kGFXFirmwareMEC2               "gfx_mec2.bin"
#endif
#ifndef kGFXFirmwareCE
#define kGFXFirmwareCE                 "gfx_ce.bin"
#endif
#ifndef kGFXFirmwareRLC
#define kGFXFirmwareRLC                "gfx_rlc.bin"
#endif
#ifndef kGFXFirmwareIMU
#define kGFXFirmwareIMU                "gfx_imu.bin"
#endif
#ifndef kGFXFirmwareRLCV
#define kGFXFirmwareRLCV               "gfx_rlcv.bin"
#endif
#ifndef kGFXFirmwareSMU
#define kGFXFirmwareSMU                "smu_13_0_0.bin"
#endif
#ifndef kSDMAFirmware
#define kSDMAFirmware                  "sdma_5_2_0.bin"
#endif
#ifndef kVCNFirmware
#define kVCNFirmware                   "vcn_3_1_0.bin"
#endif
#ifndef kDMCUBFirmware
#define kDMCUBFirmware                 "dmcub_1_0_0.bin"
#endif

/* Firmware-name table; terminated by nullptr. */
#define kAMDRMPSPFirmwareNameCount  24

/* ======================================================================= */
/* PSP firmware structures (realistic gfx1036 PSP layouts, stub-safe).      */
/*                                                                         */
/* Names mirror Linux amdgpu `psp_gfx_if.h` / `amdgpu_psp.h`. Packed so the */
/* layout is stable in a kext. These describe on-disk/on-DMA firmware blobs. */
/* ======================================================================= */

#pragma pack(push, 1)

/* Linux `struct psp_fw_header`. */
struct AMDRMPSPFirmwareHeader {
    uint32_t sizeBytes;             /* total size of blob incl. header      */
    uint32_t headerSizeBytes;       /* size of this header                  */
    uint16_t headerVersionMajor;
    uint16_t headerVersionMinor;
    uint16_t ipVersionMajor;        /* PSP IP version                       */
    uint16_t ipVersionMinor;
    uint32_t fwVersion;             /* firmware version                     */
    uint32_t sharedMemSizeBytes;    /* required shared memory               */
    uint32_t ucodeEntryOffsetBytes; /* offset of ucode entry from blob start*/
    uint32_t binVersion;            /* binary (build) version               */
    uint32_t ucodeVersion;          /* ucode version                        */
    uint32_t sigOffsetBytes;        /* signature offset                     */
    uint32_t sigSizeBytes;          /* signature size                       */
};

/* Linux `struct psp_fw_bin_header`. */
struct AMDRMPSPFirmwareBinHeader {
    uint32_t magic;                 /* kAMDRMPSPFirmwareMagic              */
    uint32_t version;               /* header version                      */
    uint32_t sizeBytes;             /* total blob size                     */
    uint32_t ucodeOffsetBytes;      /* offset to ucode                     */
    uint32_t ucodeSizeBytes;        /* ucode size                          */
    uint32_t sigOffsetBytes;        /* signature offset                    */
    uint32_t sigSizeBytes;          /* signature size                      */
};

#define kAMDRMPSPFirmwareMagic      0x46574531u  /* 'FWE1' */
#define kAMDRMPSPFirmwareBinMagic   0x4D414749u  /* 'MAGI' */

/* A loaded firmware image in a contiguous DMA-capable buffer. */
struct AMDRMPSPFirmwareImage {
    char     name[64];              /* firmware name (e.g. kPSPFirmwareSOS)*/
    uint32_t type;                  /* AMDRMPSPFirmwareType                */
    uint32_t version;               /* firmware version                    */
    uint64_t size;                  /* byte size (page aligned)            */
    uint64_t cpuAddr;               /* kernel virtual address (bytes ptr)  */
    uint64_t physAddr;              /* physical address                    */
    uint64_t gpuAddr;               /* GPU VA (iGPU: == phys)              */
    /* backing IOKit descriptor is owned separately; not copied here.      */
};

/* GFX firmware sub-header for PSP GFX_CMD_ID_LOAD_IP_FW. */
struct AMDRMPSPGfxFirmware {
    uint32_t fwType;                /* GFX_FW_TYPE_* / AMDRMPSPFirmwareType*/
    uint32_t fwVersion;             /* firmware version                    */
    uint32_t fwAddrLo;              /* firmware buffer phys/GPU lo         */
    uint32_t fwAddrHi;              /* firmware buffer phys/GPU hi         */
    uint32_t fwSize;                /* firmware size in bytes              */
    uint32_t memType;               /* PSP memory type (system / VRAM)     */
};

/* A single firmware record in a multi-image PSP firmware package. */
struct AMDRMPSPFirmwareEntry {
    uint32_t type;                  /* AMDRMPSPFirmwareType                */
    uint32_t offsetBytes;           /* offset into package                 */
    uint32_t sizeBytes;             /* size of this image                  */
    uint32_t version;               /* image version                       */
};

#pragma pack(pop)

/* PSP firmware type (realistic gfx1036 GFX_FW_TYPE_* names, stub-safe). */
enum AMDRMPSPFirmwareType : uint32_t {
    kAMDRMPSPFwTypeCpPfp            = 0,
    kAMDRMPSPFwTypeCpMe             = 1,
    kAMDRMPSPFwTypeCpCe             = 2,
    kAMDRMPSPFwTypeCpMeC            = 3,
    kAMDRMPSPFwTypeCpMeCMe1         = 4,
    kAMDRMPSPFwTypeCpMeCMe2         = 5,
    kAMDRMPSPFwTypeRlcG             = 6,
    kAMDRMPSPFwTypeRlcRestoreListCntl = 7,
    kAMDRMPSPFwTypeRlcRestoreListGpmMem = 8,
    kAMDRMPSPFwTypeRlcRestoreListSrmMem = 9,
    kAMDRMPSPFwTypeRlcV             = 10,
    kAMDRMPSPFwTypeRlcP             = 11,
    kAMDRMPSPFwTypeSdma0            = 12,
    kAMDRMPSPFwTypeSdma1            = 13,
    kAMDRMPSPFwTypeSdmaUcode        = 14,
    kAMDRMPSPFwTypeSdmaData         = 15,
    kAMDRMPSPFwTypeSmu              = 16,
    kAMDRMPSPFwTypeImu              = 17,
    kAMDRMPSPFwTypeVcn              = 18,
    kAMDRMPSPFwTypeDmcub            = 19,
    kAMDRMPSPFwTypeAsd              = 20,
    kAMDRMPSPFwTypeTa               = 21,
    kAMDRMPSPFwTypeSos              = 22,
    kAMDRMPSPFwTypeSysDrv           = 23,
    kAMDRMPSPFwTypeSocDrv           = 24,
    kAMDRMPSPFwTypeMax              = 25,
};

/* PSP memory type for firmware buffers. */
enum AMDRMPSPMemoryType : uint32_t {
    kAMDRMPSPMemTypeSystem      = 0,
    kAMDRMPSPMemTypeVram        = 1,
    kAMDRMPSPMemTypeGtt         = 2,
};

/* ======================================================================= */
/* PSP GFX command protocol (realistic `psp_gfx_cmd_resp`, stub-safe).      */
/* ======================================================================= */

/* PSP GFX command ids (Linux GFX_CMD_ID_*; realistic gfx1036 set). */
enum AMDRMPSPGfxCmd : uint32_t {
    kAMDRMPSPCmdLoadIpFw        = 1,   /* GFX_CMD_ID_LOAD_IP_FW      */
    kAMDRMPSPCmdTask            = 2,   /* GFX_CMD_ID_CMD_TASK        */
    kAMDRMPSPCmdLoadTos         = 3,   /* GFX_CMD_ID_LOAD_TOS        */
    kAMDRMPSPCmdRingInit        = 4,   /* GFX_CMD_ID_RING_INIT       */
    kAMDRMPSPCmdSetupVmr        = 5,   /* GFX_CMD_ID_SETUP_VMR       */
    kAMDRMPSPCmdLoadTa          = 6,   /* GFX_CMD_ID_LOAD_TA         */
    kAMDRMPSPCmdUnloadTa        = 7,   /* GFX_CMD_ID_UNLOAD_TA       */
    kAMDRMPSPCmdInvokeTa        = 8,   /* GFX_CMD_ID_INVOKE_CMD      */
    kAMDRMPSPCmdSriovSpatialPartition = 9,
    kAMDRMPSPCmdSriovCopyVfChipletRegs = 10,
    kAMDRMPSPCmdMax             = 11,
};

/* PSP ring type. */
enum AMDRMPSPRingType : uint32_t {
    kAMDRMPSPRingTypeKm         = 0,   /* PSP_RING_TYPE__KM */
    kAMDRMPSPRingTypeUm         = 1,   /* PSP_RING_TYPE__UM */
};

/* PSP command status / response. */
enum AMDRMPSPStatus : uint32_t {
    kAMDRMPSPStatusOk           = 0,
    kAMDRMPSPStatusBusy         = 1,
    kAMDRMPSPStatusFailed       = 2,
    kAMDRMPSPStatusTimeout      = 3,
    kAMDRMPSPStatusNotReady     = 4,
    kAMDRMPSPStatusNoMemory     = 5,
    kAMDRMPSPStatusBadArgument  = 6,
    kAMDRMPSPStatusUnsupported  = 7,
};

#pragma pack(push, 1)

/* Linux `struct psp_gfx_cmd_load_ip_fw`. */
struct AMDRMPSPCmdLoadIpFw {
    uint32_t fwType;                /* GFX_FW_TYPE_*                        */
    uint32_t fwVersion;             /* firmware version                     */
    uint32_t fwAddrLo;              /* firmware buffer addr lo              */
    uint32_t fwAddrHi;              /* firmware buffer addr hi              */
    uint32_t fwSize;                /* firmware size bytes                  */
    uint32_t memType;               /* AMDRMPSPMemoryType                   */
};

/* Linux `struct psp_gfx_cmd_resp`. */
struct AMDRMPSPGfxCmdResp {
    uint32_t bufSize;               /* size of this command buffer          */
    uint32_t bufVersion;            /* version of command buffer format     */
    uint32_t cmdId;                 /* AMDRMPSPGfxCmd                       */
    uint32_t frameId;               /* command frame id                     */
    uint32_t cmdBufAddrLo;          /* command buffer addr lo               */
    uint32_t cmdBufAddrHi;          /* command buffer addr hi               */
    uint32_t respBufAddrLo;         /* response buffer addr lo              */
    uint32_t respBufAddrHi;         /* response buffer addr hi              */
    uint32_t fenceAddrLo;           /* completion fence addr lo             */
    uint32_t fenceAddrHi;           /* completion fence addr hi             */
    uint32_t fenceValue;            /* completion fence value               */
    uint32_t pad0;

    /* payload (union flattened) */
    AMDRMPSPCmdLoadIpFw loadIpFw;   /* for kAMDRMPSPCmdLoadIpFw             */
    uint32_t payload[16];           /* generic payload dwords               */

    /* response section (filled by PSP) */
    uint32_t respStatus;            /* AMDRMPSPStatus                       */
    uint32_t respData[15];
};

/* Linux `struct psp_gfx_rb_frame` (PSP km-ring buffer frame). */
struct AMDRMPSPRingFrame {
    uint32_t bufDesc[4];            /* 16 bytes: buffer descriptor          */
    uint32_t cmdDesc[16];           /* 64 bytes: command descriptor         */
    uint32_t bufSize;               /* command buffer size                  */
    uint32_t bufVersion;            /* command buffer version               */
    uint32_t pad[2];
};

#pragma pack(pop)

#define kAMDRMPSPRingFrameDWORDs    24u
#define kAMDRMPSPRingFrameBytes     (kAMDRMPSPRingFrameDWORDs * 4u)
#define kAMDRMPSPCmdBufVersion      1u

/* ======================================================================= */
/* PSP message queue (software queue feeding the PSP ring).                 */
/* ======================================================================= */

struct AMDRMPSPMessage {
    uint32_t cmd;                   /* AMDRMPSPGfxCmd                       */
    uint32_t arg0;
    uint32_t arg1;
    uint64_t addr;                  /* GPU/phys address (lo/hi)             */
    uint32_t flags;
    uint32_t reserved;
};

#define kAMDRMPSPMessageQueueMax    128u

struct AMDRMPSPMessageQueue {
    AMDRMPSPMessage entries[kAMDRMPSPMessageQueueMax];
    uint32_t        head;           /* dequeue index                        */
    uint32_t        tail;           /* enqueue index                        */
    uint32_t        count;
    bool            initialized;
};

/* ======================================================================= */
/* PSP ring buffer state.                                                  */
/* ======================================================================= */

#define kAMDRMPSPRingDefaultBytes   (4u * 1024u)   /* 4 KiB PSP km-ring     */
#define kAMDRMPSPPageSize           4096u

struct AMDRMPSPRing {
    IOBufferMemoryDescriptor *mem;  /* ring backing (IOKit)                 */
    volatile uint32_t        *base; /* CPU VA (getBytesNoCopy)              */
    uint64_t                  phys; /* physical address                     */
    uint64_t                  gpuAddr; /* GPU VA (iGPU: == phys)             */
    uint32_t                  sizeBytes; /* total ring bytes               */
    uint32_t                  numFrames;  /* frames = size/frameSize        */
    uint32_t                  mask;      /* numFrames - 1 (pow2)           */
    uint32_t                  wptr;      /* write pointer (frames)         */
    uint32_t                  rptr;      /* read pointer (frames)          */
    uint32_t                  ringType;  /* AMDRMPSPRingType               */
    bool                      initialized;
    bool                      active;
};

/* ======================================================================= */
/* PSP class.                                                              */
/* ======================================================================= */

class AMDRMPSP {
public:
    AMDRMPSP();
    ~AMDRMPSP();

    /* ---- lifecycle ---- */
    bool init(AMDRM *amdrm = nullptr,
              volatile uint8_t *mmio = nullptr,
              uint64_t mmioSize = 0);
    void shutdown();

    /* ---- register access (stub-safe) ---- */
    uint32_t rreg(uint32_t offset) const;
    void     wreg(uint32_t offset, uint32_t value);

    /* ---- PSP ready ---- */
    bool pspWaitReady(uint64_t timeoutMs = 1000);     /* PSP wait ready      */
    bool pspWaitReady(uint32_t readyMask, uint64_t timeoutMs);
    bool pspIsReady() const { return m_ready; }
    uint32_t pspReadResponse() const { return rreg(kPSP_C2PMSG_RESPONSE); }
    uint32_t pspReadFence() const { return rreg(kPSP_C2PMSG_FENCE); }

    /* ---- PSP ring init + RPTR/WPTR ---- */
    bool pspRingInit(uint32_t ringBytes = kAMDRMPSPRingDefaultBytes,
                     uint32_t ringType = kAMDRMPSPRingTypeKm);
    void pspRingShutdown();
    bool pspRingActive() const { return m_ring.active; }

    uint32_t pspReadRptr() const;                     /* PSP RPTR            */
    uint32_t pspReadWptr() const;                     /* PSP WPTR            */
    uint32_t pspReadRptrReg() const;                  /* PSP RPTR register   */
    uint32_t pspReadWptrReg() const;                  /* PSP WPTR register   */
    void     pspWriteWptr(uint32_t wptr);             /* PSP WPTR write      */
    void     pspWriteRptr(uint32_t rptr);             /* PSP RPTR write      */
    uint32_t pspRingWptr() const { return m_ring.wptr; }
    uint32_t pspRingRptr() const { return m_ring.rptr; }

    /* ---- PSP message queue ---- */
    bool pspMessageQueueInit();
    void pspMessageQueueReset();
    bool pspQueueMessage(const AMDRMPSPMessage *msg); /* enqueue             */
    bool pspDequeueMessage(AMDRMPSPMessage *out);     /* dequeue             */
    bool pspMessageQueueEmpty() const { return m_queue.count == 0; }
    uint32_t pspMessageQueueCount() const { return m_queue.count; }

    /* submit one queued message onto the PSP ring + kick. */
    bool pspSubmitQueued();

    /* ---- PSP ring submit (raw) ---- */
    bool pspRingSubmit(const AMDRMPSPRingFrame *frame);
    bool pspKick();                                   /* write WPTR          */

    /* ---- PSP GFX command ---- */
    bool pspSubmitGfxCmd(const AMDRMPSPGfxCmdResp *cmd, uint32_t timeoutMs = 1000);
    bool pspRingInitCmd();                            /* GFX_CMD_ID_RING_INIT */

    /* ---- PSP firmware loading (IOBufferMemoryDescriptor) ---- */
    bool pspLoadFirmware(const char *name, const void *data, size_t size);
    bool pspLoadFirmware(const char *name, const void *data, size_t size,
                         uint32_t fwType, uint32_t fwVersion);
    bool pspLoadFirmwareName(const char *name);       /* stub: name only      */
    bool pspLoadFirmwareBuffer(const char *name,
                               IOBufferMemoryDescriptor *fwMem,
                               uint64_t fwGpuAddr,
                               size_t size,
                               uint32_t fwType = kAMDRMPSPFwTypeMax,
                               uint32_t fwVersion = 0);

    /* Allocate a contiguous DMA firmware buffer via IOKit. Caller releases. */
    static IOBufferMemoryDescriptor *pspAllocFirmwareBuffer(size_t size,
                                                            const void *data = nullptr,
                                                            uint64_t *outPhys = nullptr,
                                                            void **outCpu = nullptr);

    /* ---- firmware name table ---- */
    static uint32_t pspFirmwareNameCount();
    static const char *pspFirmwareName(uint32_t index);

    /* ---- init helper: PSP init ---- */
    bool pspInit();                                   /* full PSP init        */

private:
    AMDRM            *m_amdrm;        /* optional parent driver             */
    volatile uint8_t *m_mmio;         /* optional raw MMIO base             */
    uint64_t          m_mmioSize;     /* MMIO size for bounds checks        */

    bool              m_initialized;
    bool              m_ready;

    IOLock           *m_lock;         /* queue + ring lock (IOLockAlloc)    */

    AMDRMPSPRing      m_ring;
    AMDRMPSPMessageQueue m_queue;

    uint32_t          m_frameId;      /* monotonically increasing frame id  */
    uint32_t          m_fenceSeqno;
};

#endif /* AMDRM_PSP_H */
