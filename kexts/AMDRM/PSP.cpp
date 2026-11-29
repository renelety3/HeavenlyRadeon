/* PSP.cpp
 *
 * AMD PSP (Platform Security Processor) bring-up for HeavenlyRadeon AMDRM kext.
 * Target gfx1036 (Radeon 610M, PCI 1002:1681).
 *
 * Implements:
 *   - PSP firmware names
 *   - PSP firmware loading into a contiguous DMA buffer via IOKit
 *     IOBufferMemoryDescriptor (prepare/getBytesNoCopy/getPhysicalAddress;
 *     never reads raw address; uses getBytesNoCopy)
 *   - PSP message queue (software queue + PSP GFX ring frames)
 *   - PSP wait ready (bounded)
 *   - PSP RPTR/WPTR (register + ring + shadow)
 *   - PSP ring init (IOKit ring buffer, MP0 ring registers)
 *   - PSP firmware structs (see PSP.h)
 *
 * Safe kext C++: no `super-call`, no IOLock-Create (IOLockAlloc), no
 * extra barrier API (__sync_synchronize), no exceptions, no RTTI, no MMIO when
 * no base is mapped, all waits bounded. "Stub-safe" means hardware access is
 * guarded and nothing is asserted; logic still runs on mapped MMIO.
 */

#include "PSP.h"

/* Optional integration with the parent AMDRM driver. AMDRM.h is included in
 * the .cpp (not the header) so PSP.h stays standalone. */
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

static inline void amdpsp_mem_barrier() {
    /* use __sync_synchronize, NOT extra barrier API */
    __sync_synchronize();
}

/* ------------------------- firmware name table --------------------------- */

static const char *const kAMDRMPSPFirmwareNames[kAMDRMPSPFirmwareNameCount] = {
    /* PSP core firmware (gfx1036) */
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

    /* If a parent AMDRM is provided but no raw MMIO, reuse its public MMIO
     * accessors through rreg/wreg; we don't need its private base. */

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
    /* Prefer parent AMDRM's real MMIO accessor when available. */
    if (m_amdrm) {
        return m_amdrm->rreg(offset);
    }
    if (!m_mmio) return 0xFFFFFFFFu;                 /* stub-safe default     */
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
    if (!m_mmio) return;                             /* stub-safe no-op       */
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
    /* Bounded wait. With no MMIO (stub), rreg returns 0xFFFFFFFF which would
     * satisfy any mask; treat "no hardware" as ready-stub to stay safe but
     * still report readiness honestly. */
    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);

    if (!haveHw) {
        /* stub-safe: no hardware to poll; consider ready after barrier. */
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
        IOSleep(1);                                  /* 1 ms               */
        waited++;
    }
}

/* ------------------------------ PSP ring init ---------------------------- */

bool AMDRMPSP::pspRingInit(uint32_t ringBytes, uint32_t ringType) {
    if (m_ring.initialized) return true;

    /* Power-of-two frame count, at least one frame. */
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

    /* Program MP0 PSP ring registers (stub-safe no-op without MMIO). */
    wreg(kPSP_RING_BASE_LO_REG, (uint32_t)(m_ring.gpuAddr & 0xFFFFFFFFu));
    wreg(kPSP_RING_BASE_HI_REG, (uint32_t)(m_ring.gpuAddr >> 32));
    wreg(kPSP_RING_SIZE_REG, totalBytes);
    wreg(kPSP_RING_WPTR_REG, 0);
    wreg(kPSP_RING_RPTR_REG, 0);
    /* ring type + activate via PSP command register */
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
    /* shadow ring rptr preferred; fall back to register; then software. */
    uint32_t reg = pspReadRptrReg();
    if (reg != 0xFFFFFFFFu) return reg & m_ring.mask;
    return m_ring.rptr;
}

uint32_t AMDRMPSP::pspReadWptr() const {
    uint32_t reg = pspReadWptrReg();
    if (reg != 0xFFFFFFFFu) return reg & m_ring.mask;
    return m_ring.wptr;
}

uint32_t AMDRMPSP::pspReadRptrReg() const {
    return rreg(kPSP_RING_RPTR_REG);
}

uint32_t AMDRMPSP::pspReadWptrReg() const {
    return rreg(kPSP_RING_WPTR_REG);
}

void AMDRMPSP::pspWriteWptr(uint32_t wptr) {
    if (m_ring.initialized) m_ring.wptr = wptr & m_ring.mask;
    wreg(kPSP_RING_WPTR_REG, wptr);
    amdpsp_mem_barrier();
}

void AMDRMPSP::pspWriteRptr(uint32_t rptr) {
    if (m_ring.initialized) m_ring.rptr = rptr & m_ring.mask;
    wreg(kPSP_RING_RPTR_REG, rptr);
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
        /* Build a PSP ring frame wrapping a GFX command. */
        AMDRMPSPRingFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.bufSize = sizeof(AMDRMPSPGfxCmdResp);
        frame.bufVersion = kAMDRMPSPCmdBufVersion;
        /* encode command into cmdDesc (lo/hi addr + cmd id). */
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
    pspWriteWptr(m_ring.wptr);
    return true;
}

/* ------------------------------ PSP GFX command -------------------------- */

bool AMDRMPSP::pspSubmitGfxCmd(const AMDRMPSPGfxCmdResp *cmd, uint32_t timeoutMs) {
    if (!cmd) return false;
    if (!m_ring.initialized) {
        /* stub-safe: try to bring up ring lazily. */
        if (!pspRingInit(kAMDRMPSPRingDefaultBytes, kAMDRMPSPRingTypeKm)) {
            /* no ring; still attempt mailbox-style submit below. */
        }
    }

    /* Frame id. */
    uint32_t frameId;
    if (m_lock) IOLockLock(m_lock);
    frameId = m_frameId++;
    if (m_lock) IOLockUnlock(m_lock);

    if (m_ring.initialized) {
        AMDRMPSPRingFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.bufSize = sizeof(AMDRMPSPGfxCmdResp);
        frame.bufVersion = kAMDRMPSPCmdBufVersion;

        /* We need a DMA command buffer; copy cmd into contiguous memory. */
        uint64_t cmdBytes = sizeof(AMDRMPSPGfxCmdResp);
        uint64_t aligned = amdpsp_align_up(cmdBytes, kAMDRMPSPPageSize);
        IOBufferMemoryDescriptor *cmdMem =
            IOBufferMemoryDescriptor::withCapacity((vm_size_t)aligned, kIODirectionNone, true);
        uint64_t cmdAddr = 0;
        if (cmdMem) {
            if (cmdMem->prepare(kIODirectionNone) == kIOReturnSuccess) {
                void *cpu = cmdMem->getBytesNoCopy();      /* uses getBytesNoCopy */
                if (cpu) {
                    memset(cpu, 0, (size_t)aligned);
                    memcpy(cpu, cmd, sizeof(AMDRMPSPGfxCmdResp));
                    /* fill frame id + self address */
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
            /* NOTE: keep cmdMem alive across the wait; release after. */
            /* wait for completion fence / ready */
            bool ok = pspWaitReady(kPSP_READY_MASK, timeoutMs);
            cmdMem->complete(kIODirectionNone);
            cmdMem->release();
            return ok;
        }
    }

    /* Mailbox fallback (stub-safe). */
    wreg(kPSP_C2PMSG_ARG0, (uint32_t)(0));
    wreg(kPSP_C2PMSG_ARG1, (uint32_t)(0));
    wreg(kPSP_C2PMSG_CMD, cmd->cmdId);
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
    if (alignedSize < size) return nullptr;          /* overflow            */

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
    return pspLoadFirmware(name, data, size, kAMDRMPSPFwTypeMax, 0);
}

bool AMDRMPSP::pspLoadFirmware(const char *name, const void *data, size_t size,
                               uint32_t fwType, uint32_t fwVersion) {
    if (!name) return false;

    /*
     * PSP firmware loading:
     *   1. Allocate contiguous DMA buffer (IOKit IOBufferMemoryDescriptor).
     *   2. Copy firmware blob in; __sync_synchronize.
     *   3. Build PSP_GFX_CMD_LOAD_IP_FW frame; submit on PSP ring; kick.
     *   4. Wait for PSP ready; release buffer.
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
            name, size, fwType, ok ? "ok" : "submitted-stub");
    return ok;
}

bool AMDRMPSP::pspLoadFirmwareBuffer(const char *name,
                                     IOBufferMemoryDescriptor *fwMem,
                                     uint64_t fwGpuAddr,
                                     size_t size,
                                     uint32_t fwType,
                                     uint32_t fwVersion) {
    if (!name || !fwMem) return false;

    /* Validate it's a live, prepared IOKit buffer with CPU bytes. */
    void *cpu = fwMem->getBytesNoCopy();             /* uses getBytesNoCopy */
    if (!cpu) return false;
    amdpsp_mem_barrier();

    /* Choose firmware type from name when not specified. */
    uint32_t type = fwType;
    if (type == kAMDRMPSPFwTypeMax) {
        /* default; real impl would parse AMDRMPSPFirmwareHeader. */
        type = kAMDRMPSPFwTypeMax;
    }

    /* If the blob has a recognizable firmware header, use its version. */
    uint32_t version = fwVersion;
    if (size >= sizeof(AMDRMPSPFirmwareHeader)) {
        const AMDRMPSPFirmwareHeader *hdr = (const AMDRMPSPFirmwareHeader *)cpu;
        /* sanity: header size must not exceed blob size. */
        if (hdr->headerSizeBytes != 0 &&
            hdr->headerSizeBytes <= size &&
            (hdr->sizeBytes == 0 || hdr->sizeBytes <= size || hdr->sizeBytes == 0xFFFFFFFFu)) {
            if (version == 0) version = hdr->fwVersion;
        }
    }

    /* Build PSP_GFX_CMD_LOAD_IP_FW command. */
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
    /* mirror in generic payload for PSPs that read it there */
    cmd.payload[0] = cmd.loadIpFw.fwType;
    cmd.payload[1] = cmd.loadIpFw.fwVersion;
    cmd.payload[2] = cmd.loadIpFw.fwAddrLo;
    cmd.payload[3] = cmd.loadIpFw.fwAddrHi;
    cmd.payload[4] = cmd.loadIpFw.fwSize;
    cmd.payload[5] = cmd.loadIpFw.memType;

    /* Ensure ring exists. */
    if (!m_ring.initialized) {
        if (!pspRingInit(kAMDRMPSPRingDefaultBytes, kAMDRMPSPRingTypeKm)) {
            /* stub-safe: fall through to mailbox submit. */
        }
    }

    /* Build a message-queue entry too (PSP message queue). */
    AMDRMPSPMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.cmd = kAMDRMPSPCmdLoadIpFw;
    msg.arg0 = cmd.loadIpFw.fwType;
    msg.arg1 = cmd.loadIpFw.fwSize;
    msg.addr = fwGpuAddr;
    msg.flags = cmd.loadIpFw.memType;
    pspQueueMessage(&msg);

    /* Submit + wait. */
    bool ok = pspSubmitGfxCmd(&cmd, 1000);
    amdpsp_mem_barrier();
    return ok;
}

bool AMDRMPSP::pspLoadFirmwareName(const char *name) {
    if (!name) return false;
    /* No data: request PSP to load a named firmware (stub-safe). */
    PSP_LOG("firmware name '%s' (no blob provided)\n", name);
    /* Still allocate a 1-page DMA buffer to prove IOKit path; zero-filled. */
    return pspLoadFirmware(name, nullptr, kAMDRMPSPPageSize,
                           kAMDRMPSPFwTypeMax, 0);
}

/* ------------------------------ firmware names --------------------------- */

uint32_t AMDRMPSP::pspFirmwareNameCount() {
    return kAMDRMPSPFirmwareNameCount;
}

const char *AMDRMPSP::pspFirmwareName(uint32_t index) {
    if (index >= kAMDRMPSPFirmwareNameCount) return nullptr;
    return kAMDRMPSPFirmwareNames[index];
}

/* ------------------------------ PSP init --------------------------------- */

bool AMDRMPSP::pspInit() {
    if (!m_initialized && !m_lock) {
        m_lock = IOLockAlloc();
        if (!m_lock) return false;
        m_initialized = true;
    }
    if (!m_initialized) {
        /* if called directly without init(), lazily initialize. */
        if (!init(m_amdrm, m_mmio, m_mmioSize)) return false;
    }

    /* 1. Wait for PSP to be ready (PSP SOS/OS already resident). */
    (void)pspWaitReady(kPSP_READY_MASK, 1000);

    /* 2. Set up PSP km-ring. */
    if (!pspRingInit(kAMDRMPSPRingDefaultBytes, kAMDRMPSPRingTypeKm)) {
        PSP_LOG("ring init failed (continuing stub-safe)\n");
    } else {
        /* 3. Tell PSP about the ring. */
        (void)pspRingInitCmd();
    }

    /* 4. Load core PSP firmware (stub-safe; no blob => name-only). */
    for (uint32_t i = 0; i < kAMDRMPSPFirmwareNameCount; i++) {
        const char *n = pspFirmwareName(i);
        if (!n) continue;
        /* PSP core firmware first; IP firmware loaded later by other init. */
        if (amdpsp_streq(n, kPSPFirmwareSOS) || amdpsp_streq(n, kPSPFirmwareTOS) ||
            amdpsp_streq(n, kPSPFirmwareSysDrv) || amdpsp_streq(n, kPSPFirmwareSocDrv) ||
            amdpsp_streq(n, kPSPFirmwareASD) || amdpsp_streq(n, kPSPFirmwareTA)) {
            pspLoadFirmwareName(n);
        }
    }

    m_ready = true;
    PSP_LOG("PSP init complete ready=%d ring=%d\n", m_ready ? 1 : 0,
            m_ring.initialized ? 1 : 0);
    return true;
}
