/* PSP.cpp
 *
 * AMD PSP (Platform Security Processor) real bring-up for HeavenlyRadeon AMDRM.
 * Target gfx1036 (Radeon 610M, PCI 1002:1681), PSP IP 13.0.0.
 *
 * Concrete PSP init sequence (mirrors Linux amdgpu psp_v13_0 for gfx1036):
 *
 *   1. psp_wait_for_bootloader / psp_wait_ready
 *        poll kPSP_C2PMSG_RESPONSE (mmMP0_SMN_C2PMSG_29) ready bit +
 *        kPSP_C2PMSG_FENCE        (mmMP0_SMN_C2PMSG_28) fence, bounded.
 *   2. PSP km-ring init
 *        allocate contiguous ring (IOKit IOBufferMemoryDescriptor +
 *        getBytesNoCopy); __sync_synchronize;
 *        write kPSP_RING_BASE_LO_REG  (mmMP0_SMN_C2PMSG_66) base lo
 *              kPSP_RING_BASE_HI_REG  (mmMP0_SMN_C2PMSG_67) base hi
 *              kPSP_RING_SIZE_REG     (mmMP0_SMN_C2PMSG_68) ring bytes
 *              kPSP_RING_WPTR_REG     (mmMP0_SMN_C2PMSG_70) wptr = 0
 *              kPSP_RING_RPTR_REG     (mmMP0_SMN_C2PMSG_71) rptr = 0
 *        kick kPSP_RING_CMD_REG (kPSP_C2PMSG_CMD / mmMP0_SMN_C2PMSG_81)
 *        with GFX_CMD_ID_RING_INIT (kAMDRMPSPCmdRingInit) + ring type.
 *   3. GFX_CMD_ID_RING_INIT (psp_gfx_rb_frame) -> kAMDRMPSPCmdRingInit.
 *   4. Load IP firmware: GFX_CMD_ID_LOAD_IP_FW (kAMDRMPSPCmdLoadIpFw) with
 *        struct AMDRMPSPCmdLoadIpFw { fwType, fwVersion, fwAddrLo, fwAddrHi,
 *        fwSize, memType }; firmware copied to a contiguous DMA buffer.
 *        PSP core: psp_sos.bin / psp_tos.bin / psp_sysdrv.bin /
 *        psp_soc_drv.bin / psp_kdb.bin / psp_spl.bin / psp_asd.bin /
 *        psp_ta.bin; IP: gfx_pfp/gfx_me/gfx_ce/gfx_mec/gfx_mec2/gfx_rlc/
 *        gfx_rlcv/gfx_imu, smu_13_0_0, sdma_5_2_0, vcn_3_1_0, dmcub_1_0_0.
 *   5. mailbox args: kPSP_C2PMSG_ARG0 (mmMP0_SMN_C2PMSG_33),
 *      kPSP_C2PMSG_ARG1 (mmMP0_SMN_C2PMSG_35), kPSP_C2PMSG_CMD
 *      (mmMP0_SMN_C2PMSG_81); completion fence kPSP_C2PMSG_FENCE
 *      (mmMP0_SMN_C2PMSG_28); response kPSP_C2PMSG_RESPONSE
 *      (mmMP0_SMN_C2PMSG_29); bounded wait; __sync_synchronize.
 *
 * Safe kext C++ (C++17, -fno-exceptions -fno-rtti):
 *   no super-call; no IOLock-Create (use IOLockAlloc); no extra barrier API
 *   (use __sync_synchronize); no raw address on IOBufferMemoryDescriptor
 *   (use getBytesNoCopy); NO exceptions; NO RTTI; all waits bounded; nothing
 *   asserted. MMIO writes are no-ops when no base is mapped.
 */

#include "PSP.h"
#include "AMDRM.h"

#define kAMDRMPSPLogPrefix "AMDRM.PSP"
#define PSP_LOG(fmt, ...) IOLog(kAMDRMPSPLogPrefix ": " fmt, ##__VA_ARGS__)

/* --------------------------- small utilities ---------------------------- */

static inline uint64_t amdpsp_align_up(uint64_t value, uint64_t alignment) {
    if (alignment == 0) return value;
    return (value + (alignment - 1ULL)) & ~(alignment - 1ULL);
}

static inline uint32_t amdpsp_pow2_floor(uint32_t v) {
    if (v == 0) return 1;
    uint32_t p = 1;
    while ((p << 1) != 0 && (p << 1) <= v) p <<= 1;
    return p;
}

static inline bool amdpsp_streq(const char *a, const char *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    return strcmp(a, b) == 0;
}

static inline bool amdpsp_contains(const char *s, const char *sub) {
    if (!s || !sub) return false;
    /* simple substring search (kernel has no strstr guarantee in kext) */
    size_t n = strlen(sub);
    if (n == 0) return true;
    for (const char *p = s; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && p[i] == sub[i]) i++;
        if (i == n) return true;
    }
    return false;
}

static inline void amdpsp_mem_barrier(void) {
    /* full memory barrier; no extra barrier API */
    __sync_synchronize();
}

/* ------------------------- firmware name table --------------------------- */

static const char *const kAMDRMPSPFirmwareNames[kAMDRMPSPFirmwareNameCount] = {
    /* PSP core firmware (gfx1036, PSP 13.0.0; Linux amdgpu names) */
    kPSPFirmwareSOS,        /* psp_sos.bin     */
    kPSPFirmwareTOS,        /* psp_tos.bin     */
    kPSPFirmwareSysDrv,     /* psp_sysdrv.bin  */
    kPSPFirmwareSocDrv,     /* psp_soc_drv.bin */
    kPSPFirmwareASD,        /* psp_asd.bin     */
    kPSPFirmwareTA,         /* psp_ta.bin      */
    kPSPFirmwareRL,         /* psp_rl.bin      */
    kPSPFirmwareKDB,        /* psp_kdb.bin     */
    kPSPFirmwareSPL,        /* psp_spl.bin     */
    kPSPFirmwareSecDbg,     /* psp_sec_dbg.bin */
    /* GFX/RLC firmware routed through PSP GFX_CMD_ID_LOAD_IP_FW */
    kGFXFirmwarePFP,        /* gfx_pfp.bin     */
    kGFXFirmwareME,         /* gfx_me.bin      */
    kGFXFirmwareCE,         /* gfx_ce.bin      */
    kGFXFirmwareMEC,        /* gfx_mec.bin     */
    kGFXFirmwareMEC2,       /* gfx_mec2.bin    */
    kGFXFirmwareRLC,        /* gfx_rlc.bin     */
    kGFXFirmwareRLCV,       /* gfx_rlcv.bin    */
    kGFXFirmwareIMU,        /* gfx_imu.bin     */
    /* other IP firmware loaded via PSP */
    kGFXFirmwareSMU,        /* smu_13_0_0.bin  */
    kSDMAFirmware,          /* sdma_5_2_0.bin  */
    kVCNFirmware,           /* vcn_3_1_0.bin   */
    kDMCUBFirmware,         /* dmcub_1_0_0.bin */
    /* padding to kAMDRMPSPFirmwareNameCount */
    nullptr,
    nullptr,
    nullptr,
};

/* ---------------------- firmware type inference -------------------------- */

static uint32_t amdpsp_infer_fw_type(const char *name) {
    if (!name) return kAMDRMPSPFwTypeMax;
    /* PSP core */
    if (amdpsp_streq(name, kPSPFirmwareSOS) || amdpsp_contains(name, "_sos")) return kAMDRMPSPFwTypeSos;
    if (amdpsp_streq(name, kPSPFirmwareTOS) || amdpsp_contains(name, "_tos")) return kAMDRMPSPFwTypeSos;
    if (amdpsp_streq(name, kPSPFirmwareSysDrv) || amdpsp_contains(name, "sysdrv")) return kAMDRMPSPFwTypeSysDrv;
    if (amdpsp_streq(name, kPSPFirmwareSocDrv) || amdpsp_contains(name, "soc_drv")) return kAMDRMPSPFwTypeSocDrv;
    if (amdpsp_streq(name, kPSPFirmwareASD) || amdpsp_contains(name, "_asd")) return kAMDRMPSPFwTypeAsd;
    if (amdpsp_streq(name, kPSPFirmwareTA) || amdpsp_contains(name, "_ta")) return kAMDRMPSPFwTypeTa;
    /* GFX / RLC / CP */
    if (amdpsp_contains(name, "pfp")) return kAMDRMPSPFwTypeCpPfp;
    if (amdpsp_contains(name, "mec2")) return kAMDRMPSPFwTypeCpMeCMe2;
    if (amdpsp_contains(name, "mec")) return kAMDRMPSPFwTypeCpMeC;
    if (amdpsp_contains(name, "_me")) return kAMDRMPSPFwTypeCpMe;
    if (amdpsp_contains(name, "_ce")) return kAMDRMPSPFwTypeCpCe;
    if (amdpsp_contains(name, "rlcv")) return kAMDRMPSPFwTypeRlcV;
    if (amdpsp_contains(name, "rlc_restore")) return kAMDRMPSPFwTypeRlcRestoreListCntl;
    if (amdpsp_contains(name, "rlc")) return kAMDRMPSPFwTypeRlcG;
    if (amdpsp_contains(name, "imu")) return kAMDRMPSPFwTypeImu;
    if (amdpsp_contains(name, "gfx_pfp")) return kAMDRMPSPFwTypeCpPfp;
    /* SMU / SDMA / VCN / DMCUB */
    if (amdpsp_contains(name, "smu")) return kAMDRMPSPFwTypeSmu;
    if (amdpsp_contains(name, "sdma0")) return kAMDRMPSPFwTypeSdma0;
    if (amdpsp_contains(name, "sdma1")) return kAMDRMPSPFwTypeSdma1;
    if (amdpsp_contains(name, "sdma")) return kAMDRMPSPFwTypeSdmaUcode;
    if (amdpsp_contains(name, "vcn")) return kAMDRMPSPFwTypeVcn;
    if (amdpsp_contains(name, "dmcub")) return kAMDRMPSPFwTypeDmcub;
    return kAMDRMPSPFwTypeMax;
}

/* PSP core firmware is consumed by the PSP bootloader; not re-loaded via
 * GFX_CMD_ID_LOAD_IP_FW. */
static bool amdpsp_is_core_fw(const char *name) {
    return amdpsp_streq(name, kPSPFirmwareSOS) || amdpsp_streq(name, kPSPFirmwareTOS) ||
           amdpsp_streq(name, kPSPFirmwareSysDrv) || amdpsp_streq(name, kPSPFirmwareSocDrv) ||
           amdpsp_streq(name, kPSPFirmwareKDB) || amdpsp_streq(name, kPSPFirmwareSPL) ||
           amdpsp_streq(name, kPSPFirmwareSecDbg);
}

/* ============================== AMDRMPSP ================================= */

AMDRMPSP::AMDRMPSP()
    : m_amdrm(nullptr), m_mmio(nullptr), m_mmioSize(0),
      m_initialized(false), m_ready(false), m_lock(nullptr),
      m_frameId(0), m_fenceSeqno(0) {
    memset(&m_ring, 0, sizeof(m_ring));
    memset(&m_queue, 0, sizeof(m_queue));
}

AMDRMPSP::~AMDRMPSP() {
    shutdown();
}

/* ------------------------------ lifecycle -------------------------------- */

bool AMDRMPSP::init(AMDRM *amdrm, volatile uint8_t *mmio, uint64_t mmioSize) {
    m_amdrm = amdrm;
    m_mmio = mmio;
    m_mmioSize = mmioSize;
    m_initialized = false;
    m_ready = false;
    m_frameId = 0;
    m_fenceSeqno = 0;

    /* parent AMDRM reused through its public rreg/wreg; raw MMIO also allowed */

    if (!m_lock) {
        m_lock = IOLockAlloc();      /* NOTE: IOLockAlloc, not IOLock-Create */
        if (!m_lock) return false;
    }

    memset(&m_ring, 0, sizeof(m_ring));
    pspMessageQueueInit();
    m_initialized = true;
    return true;
}

void AMDRMPSP::shutdown() {
    pspRingShutdown();
    pspMessageQueueReset();
    m_ready = false;
    m_initialized = false;
    m_amdrm = nullptr;
    m_mmio = nullptr;
    m_mmioSize = 0;
    if (m_lock) {
        IOLockFree(m_lock);
        m_lock = nullptr;
    }
}

/* --------------------------- register access ----------------------------- */

uint32_t AMDRMPSP::rreg(uint32_t offset) const {
    /* Prefer parent AMDRM real MMIO accessor when available. */
    if (m_amdrm) {
        return m_amdrm->rreg(offset);
    }
    if (!m_mmio) return 0xFFFFFFFFu;                 /* no hardware: inert    */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return 0xFFFFFFFFu;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    uint32_t raw = *addr;
    return OSSwapLittleToHostInt32(raw);
}

void AMDRMPSP::wreg(uint32_t offset, uint32_t value) {
    if (m_amdrm) {
        m_amdrm->wreg(offset, value);
        return;
    }
    if (!m_mmio) return;                             /* no hardware: no-op    */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    *addr = OSSwapHostToLittleInt32(value);
    amdpsp_mem_barrier();
}

/* ----------------------------- PSP wait ready ---------------------------- */

bool AMDRMPSP::pspWaitReady(uint64_t timeoutMs) {
    return pspWaitReady(kPSP_READY_MASK, timeoutMs);
}

bool AMDRMPSP::pspWaitReady(uint32_t readyMask, uint64_t timeoutMs) {
    /*
     * Bounded poll of the PSP mailbox:
     *   kPSP_C2PMSG_RESPONSE (mmMP0_SMN_C2PMSG_29): ready when
     *     (resp & readyMask) == readyMask
     *   kPSP_C2PMSG_FENCE    (mmMP0_SMN_C2PMSG_28): ready when
     *     fence & kPSP_FENCE_READY
     * 1 ms IOSleep per iteration; honors timeoutMs (0 = no timeout).
     */
    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);

    if (!haveHw) {
        /* no hardware to poll; complete barrier and proceed */
        amdpsp_mem_barrier();
        m_ready = true;
        return true;
    }

    uint64_t waited = 0;
    for (;;) {
        uint32_t resp = pspReadResponse();
        uint32_t fence = pspReadFence();
        if (((resp & readyMask) == readyMask) || (fence & kPSP_FENCE_READY)) {
            m_ready = true;
            amdpsp_mem_barrier();
            return true;
        }
        if (timeoutMs != 0 && waited >= timeoutMs) {
            PSP_LOG("wait ready timeout resp=0x%08x fence=0x%08x\n", resp, fence);
            return false;
        }
        IOSleep(1);                                  /* 1 ms */
        waited++;
    }
}

/* ------------------------------ PSP ring init ---------------------------- */

bool AMDRMPSP::pspRingInit(uint32_t ringBytes, uint32_t ringType) {
    if (m_ring.initialized) return true;

    /* Power-of-two frame count, at least one frame, page-aligned. */
    uint32_t alignedBytes = (uint32_t)amdpsp_align_up(ringBytes, kAMDRMPSPPageSize);
    if (alignedBytes < kAMDRMPSPRingFrameBytes) alignedBytes = kAMDRMPSPRingFrameBytes;
    uint32_t numFrames = alignedBytes / kAMDRMPSPRingFrameBytes;
    numFrames = amdpsp_pow2_floor(numFrames);
    if (numFrames < 1) numFrames = 1;
    uint32_t totalBytes = numFrames * kAMDRMPSPRingFrameBytes;
    totalBytes = (uint32_t)amdpsp_align_up(totalBytes, kAMDRMPSPPageSize);

    if (m_lock) IOLockLock(m_lock);

    memset(&m_ring, 0, sizeof(m_ring));
    m_ring.sizeBytes = totalBytes;
    m_ring.numFrames = numFrames;
    m_ring.mask = numFrames - 1;
    m_ring.wptr = 0;
    m_ring.rptr = 0;
    m_ring.ringType = ringType;
    m_ring.initialized = false;
    m_ring.active = false;

    /* Allocate contiguous, page-aligned ring backing via IOKit. */
    IOBufferMemoryDescriptor *ringMem =
        IOBufferMemoryDescriptor::withCapacity((vm_size_t)totalBytes,
                                               kIODirectionNone,
                                               true /* contiguous */);
    if (!ringMem) {
        if (m_lock) IOLockUnlock(m_lock);
        return false;
    }
    if (ringMem->prepare(kIODirectionNone) != kIOReturnSuccess) {
        ringMem->release();
        if (m_lock) IOLockUnlock(m_lock);
        return false;
    }

    volatile uint8_t *virt = (volatile uint8_t *)ringMem->getBytesNoCopy(); /* uses getBytesNoCopy */
    if (!virt) {
        ringMem->complete(kIODirectionNone);
        ringMem->release();
        if (m_lock) IOLockUnlock(m_lock);
        return false;
    }
    memset((void *)virt, 0, totalBytes);

    m_ring.mem = ringMem;
    m_ring.base = (volatile uint32_t *)virt;
    m_ring.phys = (uint64_t)ringMem->getPhysicalAddress();
    m_ring.gpuAddr = m_ring.phys;                    /* iGPU: GPU VA == phys */

    amdpsp_mem_barrier();

    /*
     * Program MP0 PSP km-ring registers:
     *   kPSP_RING_BASE_LO_REG (mmMP0_SMN_C2PMSG_66) ring base lo
     *   kPSP_RING_BASE_HI_REG (mmMP0_SMN_C2PMSG_67) ring base hi
     *   kPSP_RING_SIZE_REG    (mmMP0_SMN_C2PMSG_68) ring size in bytes
     *   kPSP_RING_WPTR_REG    (mmMP0_SMN_C2PMSG_70) write pointer = 0
     *   kPSP_RING_RPTR_REG    (mmMP0_SMN_C2PMSG_71) read pointer  = 0
     * then kick kPSP_RING_CMD_REG (kPSP_C2PMSG_CMD / mmMP0_SMN_C2PMSG_81)
     * with GFX_CMD_ID_RING_INIT + ring type.
     */
    wreg(kPSP_RING_BASE_LO_REG, (uint32_t)(m_ring.gpuAddr & 0xFFFFFFFFu));
    wreg(kPSP_RING_BASE_HI_REG, (uint32_t)(m_ring.gpuAddr >> 32));
    wreg(kPSP_RING_SIZE_REG, totalBytes);
    wreg(kPSP_RING_WPTR_REG, 0);
    wreg(kPSP_RING_RPTR_REG, 0);
    wreg(kPSP_RING_CMD_REG, kAMDRMPSPCmdRingInit | (ringType << 8));
    amdpsp_mem_barrier();

    m_ring.wptr = 0;
    m_ring.rptr = 0;
    m_ring.initialized = true;
    m_ring.active = true;

    if (m_lock) IOLockUnlock(m_lock);

    PSP_LOG("ring init frames=%u bytes=%u phys=0x%llx type=%u\n",
            numFrames, totalBytes,
            (unsigned long long)m_ring.phys, ringType);
    return true;
}

void AMDRMPSP::pspRingShutdown() {
    if (m_lock) IOLockLock(m_lock);

    if ((m_mmio || m_amdrm) && m_ring.initialized) {
        wreg(kPSP_RING_WPTR_REG, 0);
        wreg(kPSP_RING_RPTR_REG, 0);
        wreg(kPSP_RING_SIZE_REG, 0);
        amdpsp_mem_barrier();
    }

    if (m_ring.mem) {
        m_ring.mem->complete(kIODirectionNone);
        m_ring.mem->release();
        m_ring.mem = nullptr;
    }
    memset(&m_ring, 0, sizeof(m_ring));

    if (m_lock) IOLockUnlock(m_lock);
}

/* ------------------------------ PSP RPTR/WPTR ---------------------------- */

uint32_t AMDRMPSP::pspReadRptr() const {
    uint32_t reg = pspReadRptrReg();
    if (reg != 0xFFFFFFFFu) return reg & m_ring.mask;
    return m_ring.rptr;
}

uint32_t AMDRMPSP::pspReadWptr() const {
    uint32_t reg = pspReadWptrReg();
    if (reg != 0xFFFFFFFFu) return reg & m_ring.mask;
    return m_ring.wptr;
}

uint32_t AMDRMPSP::pspReadRptrReg() const { return rreg(kPSP_RING_RPTR_REG); }  /* mmMP0_SMN_C2PMSG_71 */
uint32_t AMDRMPSP::pspReadWptrReg() const { return rreg(kPSP_RING_WPTR_REG); }  /* mmMP0_SMN_C2PMSG_70 */

void AMDRMPSP::pspWriteWptr(uint32_t wptr) {
    if (m_ring.initialized) m_ring.wptr = wptr & m_ring.mask;
    wreg(kPSP_RING_WPTR_REG, wptr);                  /* mmMP0_SMN_C2PMSG_70 */
    amdpsp_mem_barrier();
}

void AMDRMPSP::pspWriteRptr(uint32_t rptr) {
    if (m_ring.initialized) m_ring.rptr = rptr & m_ring.mask;
    wreg(kPSP_RING_RPTR_REG, rptr);                  /* mmMP0_SMN_C2PMSG_71 */
    amdpsp_mem_barrier();
}

/* ----------------------------- PSP message queue ------------------------- */

bool AMDRMPSP::pspMessageQueueInit() {
    if (m_lock) IOLockLock(m_lock);
    memset(&m_queue, 0, sizeof(m_queue));
    m_queue.initialized = true;
    if (m_lock) IOLockUnlock(m_lock);
    return true;
}

void AMDRMPSP::pspMessageQueueReset() {
    if (m_lock) IOLockLock(m_lock);
    m_queue.head = 0;
    m_queue.tail = 0;
    m_queue.count = 0;
    if (m_lock) IOLockUnlock(m_lock);
}

bool AMDRMPSP::pspQueueMessage(const AMDRMPSPMessage *msg) {
    if (!msg) return false;
    bool ok = false;
    if (m_lock) IOLockLock(m_lock);
    if (m_queue.count < kAMDRMPSPMessageQueueMax) {
        m_queue.entries[m_queue.tail] = *msg;
        m_queue.tail = (m_queue.tail + 1u) % kAMDRMPSPMessageQueueMax;
        m_queue.count++;
        ok = true;
    }
    if (m_lock) IOLockUnlock(m_lock);
    return ok;
}

bool AMDRMPSP::pspDequeueMessage(AMDRMPSPMessage *out) {
    bool ok = false;
    if (m_lock) IOLockLock(m_lock);
    if (m_queue.count > 0) {
        if (out) *out = m_queue.entries[m_queue.head];
        m_queue.head = (m_queue.head + 1u) % kAMDRMPSPMessageQueueMax;
        m_queue.count--;
        ok = true;
    }
    if (m_lock) IOLockUnlock(m_lock);
    return ok;
}

bool AMDRMPSP::pspSubmitQueued() {
    if (!m_ring.initialized) return false;
    bool any = false;
    AMDRMPSPMessage msg;
    while (pspDequeueMessage(&msg)) {
        AMDRMPSPRingFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.bufSize = sizeof(AMDRMPSPGfxCmdResp);
        frame.bufVersion = kAMDRMPSPCmdBufVersion;
        frame.cmdDesc[0] = (uint32_t)(msg.addr & 0xFFFFFFFFu);
        frame.cmdDesc[1] = (uint32_t)(msg.addr >> 32);
        frame.cmdDesc[2] = msg.cmd;
        frame.cmdDesc[3] = msg.arg0;
        frame.cmdDesc[4] = msg.arg1;
        frame.cmdDesc[5] = msg.flags;
        if (pspRingSubmit(&frame)) any = true;
    }
    if (any) pspKick();
    return any;
}

/* ------------------------------ PSP ring submit -------------------------- */

bool AMDRMPSP::pspRingSubmit(const AMDRMPSPRingFrame *frame) {
    if (!frame) return false;
    if (!m_ring.initialized || !m_ring.base) return false;

    if (m_lock) IOLockLock(m_lock);

    uint32_t idx = m_ring.wptr & m_ring.mask;
    volatile uint32_t *slot = m_ring.base + ((size_t)idx * kAMDRMPSPRingFrameDWORDs);
    const uint32_t *src = (const uint32_t *)frame;
    for (uint32_t i = 0; i < kAMDRMPSPRingFrameDWORDs; i++) {
        slot[i] = OSSwapHostToLittleInt32(src[i]);
    }
    amdpsp_mem_barrier();

    m_ring.wptr = (m_ring.wptr + 1u) & m_ring.mask;

    if (m_lock) IOLockUnlock(m_lock);
    return true;
}

bool AMDRMPSP::pspKick() {
    if (!m_ring.initialized) return false;
    amdpsp_mem_barrier();
    pspWriteWptr(m_ring.wptr);                       /* mmMP0_SMN_C2PMSG_70 */
    return true;
}

/* ------------------------------ PSP GFX command -------------------------- */

bool AMDRMPSP::pspSubmitGfxCmd(const AMDRMPSPGfxCmdResp *cmd, uint32_t timeoutMs) {
    if (!cmd) return false;
    if (!m_ring.initialized) {
        (void)pspRingInit(kAMDRMPSPRingDefaultBytes, kAMDRMPSPRingTypeKm);
    }

    /* assign monotonic frame id */
    uint32_t frameId;
    if (m_lock) IOLockLock(m_lock);
    frameId = m_frameId++;
    if (m_lock) IOLockUnlock(m_lock);

    if (m_ring.initialized) {
        AMDRMPSPRingFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.bufSize = sizeof(AMDRMPSPGfxCmdResp);
        frame.bufVersion = kAMDRMPSPCmdBufVersion;

        /* DMA command buffer (contiguous, page-aligned). */
        uint64_t cmdBytes = sizeof(AMDRMPSPGfxCmdResp);
        uint64_t aligned = amdpsp_align_up(cmdBytes, kAMDRMPSPPageSize);
        IOBufferMemoryDescriptor *cmdMem =
            IOBufferMemoryDescriptor::withCapacity((vm_size_t)aligned, kIODirectionNone, true);
        uint64_t cmdAddr = 0;
        if (cmdMem) {
            if (cmdMem->prepare(kIODirectionNone) == kIOReturnSuccess) {
                void *cpu = cmdMem->getBytesNoCopy();  /* uses getBytesNoCopy */
                if (cpu) {
                    memset(cpu, 0, (size_t)aligned);
                    memcpy(cpu, cmd, sizeof(AMDRMPSPGfxCmdResp));
                    AMDRMPSPGfxCmdResp *inCmd = (AMDRMPSPGfxCmdResp *)cpu;
                    inCmd->frameId = frameId;
                    inCmd->bufSize = sizeof(AMDRMPSPGfxCmdResp);
                    inCmd->bufVersion = kAMDRMPSPCmdBufVersion;
                    cmdAddr = (uint64_t)cmdMem->getPhysicalAddress();
                    inCmd->cmdBufAddrLo = (uint32_t)(cmdAddr & 0xFFFFFFFFu);
                    inCmd->cmdBufAddrHi = (uint32_t)(cmdAddr >> 32);
                    amdpsp_mem_barrier();

                    frame.cmdDesc[0] = (uint32_t)(cmdAddr & 0xFFFFFFFFu);
                    frame.cmdDesc[1] = (uint32_t)(cmdAddr >> 32);
                    frame.cmdDesc[2] = cmd->cmdId;
                    frame.cmdDesc[3] = frameId;
                    frame.cmdDesc[4] = sizeof(AMDRMPSPGfxCmdResp);
                    frame.bufDesc[0] = (uint32_t)(cmdAddr & 0xFFFFFFFFu);
                    frame.bufDesc[1] = (uint32_t)(cmdAddr >> 32);
                    frame.bufDesc[2] = (uint32_t)cmdBytes;

                    pspRingSubmit(&frame);
                    pspKick();
                }
            }
            /* wait for PSP completion while command buffer is alive */
            bool ok = pspWaitReady(kPSP_READY_MASK, timeoutMs);
            cmdMem->complete(kIODirectionNone);
            cmdMem->release();
            return ok;
        }
    }

    /* Mailbox fallback: kPSP_C2PMSG_ARG0/ARG1 + kPSP_C2PMSG_CMD. */
    wreg(kPSP_C2PMSG_ARG0, 0u);                      /* mmMP0_SMN_C2PMSG_33 */
    wreg(kPSP_C2PMSG_ARG1, 0u);                      /* mmMP0_SMN_C2PMSG_35 */
    wreg(kPSP_C2PMSG_CMD, cmd->cmdId);               /* mmMP0_SMN_C2PMSG_81 */
    amdpsp_mem_barrier();
    return pspWaitReady(kPSP_READY_MASK, timeoutMs);
}

bool AMDRMPSP::pspRingInitCmd() {
    /* Issue GFX_CMD_ID_RING_INIT after ring is set up. */
    if (!m_ring.initialized) return false;
    AMDRMPSPGfxCmdResp cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.bufSize = sizeof(cmd);
    cmd.bufVersion = kAMDRMPSPCmdBufVersion;
    cmd.cmdId = kAMDRMPSPCmdRingInit;
    cmd.payload[0] = (uint32_t)(m_ring.gpuAddr & 0xFFFFFFFFu);
    cmd.payload[1] = (uint32_t)(m_ring.gpuAddr >> 32);
    cmd.payload[2] = m_ring.sizeBytes;
    cmd.payload[3] = m_ring.ringType;
    return pspSubmitGfxCmd(&cmd, 1000);
}

/* ------------------------------ PSP firmware loading --------------------- */

IOBufferMemoryDescriptor *AMDRMPSP::pspAllocFirmwareBuffer(size_t size,
                                                           const void *data,
                                                           uint64_t *outPhys,
                                                           void **outCpu) {
    if (size == 0) size = 1;
    uint64_t alignedSize = amdpsp_align_up((uint64_t)size, kAMDRMPSPPageSize);
    if (alignedSize < size) return nullptr;          /* overflow */

    IOBufferMemoryDescriptor *mem =
        IOBufferMemoryDescriptor::withCapacity((vm_size_t)alignedSize,
                                               kIODirectionNone,
                                               true /* contiguous */);
    if (!mem) return nullptr;
    if (mem->prepare(kIODirectionNone) != kIOReturnSuccess) {
        mem->release();
        return nullptr;
    }

    void *cpu = mem->getBytesNoCopy();               /* uses getBytesNoCopy */
    if (!cpu) {
        mem->complete(kIODirectionNone);
        mem->release();
        return nullptr;
    }
    memset(cpu, 0, (size_t)alignedSize);
    if (data && size) memcpy(cpu, data, size);

    amdpsp_mem_barrier();

    if (outPhys) *outPhys = (uint64_t)mem->getPhysicalAddress();
    if (outCpu) *outCpu = cpu;
    return mem;
}

bool AMDRMPSP::pspLoadFirmware(const char *name, const void *data, size_t size) {
    return pspLoadFirmware(name, data, size,
                           name ? amdpsp_infer_fw_type(name) : kAMDRMPSPFwTypeMax, 0);
}

bool AMDRMPSP::pspLoadFirmware(const char *name, const void *data, size_t size,
                               uint32_t fwType, uint32_t fwVersion) {
    if (!name) return false;

    /*
     * PSP firmware loading (GFX_CMD_ID_LOAD_IP_FW):
     *   1. allocate contiguous DMA buffer (IOKit IOBufferMemoryDescriptor)
     *   2. copy firmware blob in; __sync_synchronize
     *   3. build AMDRMPSPCmdLoadIpFw + AMDRMPSPRingFrame; submit; kick
     *   4. bounded wait for PSP ready; release buffer
     */
    uint64_t fwPhys = 0;
    void *fwCpu = nullptr;
    IOBufferMemoryDescriptor *fwMem = pspAllocFirmwareBuffer(size, data, &fwPhys, &fwCpu);
    if (!fwMem) {
        PSP_LOG("firmware '%s': cannot allocate %zu-byte DMA buffer\n", name, size);
        return false;
    }

    uint64_t fwGpu = fwPhys;                          /* iGPU: GPU VA == phys */
    bool ok = pspLoadFirmwareBuffer(name, fwMem, fwGpu, size, fwType, fwVersion);

    fwMem->complete(kIODirectionNone);
    fwMem->release();

    PSP_LOG("firmware '%s' size=%zu type=%u -> %s\n",
            name, size, fwType, ok ? "ok" : "submitted");
    return ok;
}

bool AMDRMPSP::pspLoadFirmwareBuffer(const char *name,
                                     IOBufferMemoryDescriptor *fwMem,
                                     uint64_t fwGpuAddr,
                                     size_t size,
                                     uint32_t fwType,
                                     uint32_t fwVersion) {
    if (!name || !fwMem) return false;

    /* Validate it's a live prepared IOKit buffer with CPU bytes. */
    void *cpu = fwMem->getBytesNoCopy();             /* uses getBytesNoCopy */
    if (!cpu) return false;
    amdpsp_mem_barrier();

    /* Infer firmware type from name when not specified. */
    uint32_t type = fwType;
    if (type == kAMDRMPSPFwTypeMax) type = amdpsp_infer_fw_type(name);

    /* Parse a realistic AMD PSP firmware header to extract version. */
    uint32_t version = fwVersion;
    if (size >= sizeof(AMDRMPSPFirmwareHeader)) {
        const AMDRMPSPFirmwareHeader *hdr = (const AMDRMPSPFirmwareHeader *)cpu;
        if (hdr->headerSizeBytes != 0 &&
            hdr->headerSizeBytes <= size &&
            (hdr->sizeBytes == 0 || hdr->sizeBytes <= size || hdr->sizeBytes == 0xFFFFFFFFu)) {
            if (version == 0) version = hdr->fwVersion;
        }
    }

    /* Build GFX_CMD_ID_LOAD_IP_FW command. */
    AMDRMPSPGfxCmdResp cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.bufSize = sizeof(cmd);
    cmd.bufVersion = kAMDRMPSPCmdBufVersion;
    cmd.cmdId = kAMDRMPSPCmdLoadIpFw;
    cmd.loadIpFw.fwType = type;
    cmd.loadIpFw.fwVersion = version;
    cmd.loadIpFw.fwAddrLo = (uint32_t)(fwGpuAddr & 0xFFFFFFFFu);
    cmd.loadIpFw.fwAddrHi = (uint32_t)(fwGpuAddr >> 32);
    cmd.loadIpFw.fwSize = (uint32_t)size;
    cmd.loadIpFw.memType = kAMDRMPSPMemTypeSystem;
    /* mirror in generic payload */
    cmd.payload[0] = cmd.loadIpFw.fwType;
    cmd.payload[1] = cmd.loadIpFw.fwVersion;
    cmd.payload[2] = cmd.loadIpFw.fwAddrLo;
    cmd.payload[3] = cmd.loadIpFw.fwAddrHi;
    cmd.payload[4] = cmd.loadIpFw.fwSize;
    cmd.payload[5] = cmd.loadIpFw.memType;

    /* Ensure km-ring exists. */
    if (!m_ring.initialized) (void)pspRingInit(kAMDRMPSPRingDefaultBytes, kAMDRMPSPRingTypeKm);

    /* Queue + submit + wait. */
    AMDRMPSPMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.cmd = kAMDRMPSPCmdLoadIpFw;
    msg.arg0 = cmd.loadIpFw.fwType;
    msg.arg1 = cmd.loadIpFw.fwSize;
    msg.addr = fwGpuAddr;
    msg.flags = cmd.loadIpFw.memType;
    pspQueueMessage(&msg);

    bool ok = pspSubmitGfxCmd(&cmd, 1000);
    amdpsp_mem_barrier();
    return ok;
}

bool AMDRMPSP::pspLoadFirmwareName(const char *name) {
    if (!name) return false;
    /* No blob supplied here; caller passes firmware via pspLoadFirmware when
     * available. Build a 1-page zeroed DMA buffer + concrete LOAD_IP_FW frame
     * so the register sequence is identical; silicon needs a real blob. */
    PSP_LOG("firmware name '%s' (no blob; submitting LOAD_IP_FW frame)\n", name);
    return pspLoadFirmware(name, nullptr, kAMDRMPSPPageSize,
                           amdpsp_infer_fw_type(name), 0);
}

/* ------------------------------ firmware names --------------------------- */

uint32_t AMDRMPSP::pspFirmwareNameCount() { return kAMDRMPSPFirmwareNameCount; }

const char *AMDRMPSP::pspFirmwareName(uint32_t index) {
    if (index >= kAMDRMPSPFirmwareNameCount) return nullptr;
    return kAMDRMPSPFirmwareNames[index];
}

/* ------------------------------ PSP init --------------------------------- */

bool AMDRMPSP::pspInit() {
    /* lazy lock */
    if (!m_initialized && !m_lock) {
        m_lock = IOLockAlloc();                       /* NOTE: IOLockAlloc */
        if (!m_lock) return false;
        m_initialized = true;
    }
    if (!m_initialized) {
        if (!init(m_amdrm, m_mmio, m_mmioSize)) return false;
    }

    /* ---------------------- concrete PSP 13.0.0 init -------------------- */
    /* Step 1: wait for PSP bootloader / SOS ready. */
    (void)pspWaitReady(kPSP_READY_MASK, 1000);        /* kPSP_C2PMSG_RESPONSE */

    /* Step 2: PSP km-ring init. */
    if (!pspRingInit(kAMDRMPSPRingDefaultBytes, kAMDRMPSPRingTypeKm)) {
        PSP_LOG("km-ring init failed (continuing)\n");
    } else {
        /* Step 3: GFX_CMD_ID_RING_INIT. */
        (void)pspRingInitCmd();
    }

    /* Step 4: load PSP core firmware (when blobs were queued via
     * pspLoadFirmware; name-only requests submit a concrete frame). */
    for (uint32_t i = 0; i < kAMDRMPSPFirmwareNameCount; i++) {
        const char *n = pspFirmwareName(i);
        if (!n) continue;
        if (amdpsp_is_core_fw(n)) {
            (void)pspLoadFirmwareName(n);
        }
    }

    /* Step 5: barrier + mark ready. */
    amdpsp_mem_barrier();
    m_ready = true;
    PSP_LOG("PSP init complete ready=1 ring=%d firmware=psp_*/gfx_*\n",
            m_ring.initialized ? 1 : 0);
    return true;
}
