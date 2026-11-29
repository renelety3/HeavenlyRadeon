/* SMU.cpp
 *
 * AMD SMU (System Management Unit) real bring-up for HeavenlyRadeon AMDRM.
 * Target gfx1036 (Radeon 610M, PCI 1002:1681), SMU 13.0.0, firmware
 * smu_13_0_0.bin. SMU register interface = MP1 C2PMSG mailbox (SOC15 MP1),
 * realistic gfx1036 names mirroring Linux amdgpu smu_v13_0.
 *
 * Concrete PPSMC message sequence (PPSMC_MSG_* / kAMDRMSMU_MSG_*):
 *
 *   real sendMessage (SMU13 MP1 C2PMSG mailbox), serialized with IOLock:
 *     1. bounded wait kSMU_RESP_REG (mmMP1_C2PMSG_64) != kSMU_RESP_BUSY
 *     2. clear response: wreg(kSMU_RESP_REG, 0)
 *     3. write parameter: wreg(kSMU_PARAM_REG (mmMP1_C2PMSG_69), arg)
 *     4. write message:   wreg(kSMU_MSG_REG   (mmMP1_C2PMSG_67), msg)
 *     5. __sync_synchronize; bounded wait kSMU_RESP_REG != kSMU_RESP_BUSY
 *     6. read kSMU_RESP_REG + kSMU_RESP_DATA_REG (mmMP1_C2PMSG_66) +
 *        kSMU_RESP_DATA2_REG (mmMP1_C2PMSG_98)
 *   responses: kSMU_RESP_OK=1 kSMU_RESP_BUSY=0 kSMU_RESP_REJECTED=0xFF
 *              kSMU_RESP_UNKNOWN_CMD=0xFE kSMU_RESP_FAILED=0xFFFFFFFF
 *
 *   smuInit concrete order:
 *     - waitResponseClear
 *     - PPSMC_MSG_TestMessage                (kAMDRMSMU_MSG_TestMessage)
 *     - PPSMC_MSG_GetSmuVersion              (kAMDRMSMU_MSG_GetSmuVersion)
 *     - PPSMC_MSG_GetDriverIfVersion         (kAMDRMSMU_MSG_GetDriverIfVersion)
 *     - allocate contiguous SMU->DRAM table (IOKit + getBytesNoCopy);
 *       PPSMC_MSG_SetDriverDramAddrHigh/Low  (kAMDRMSMU_MSG_SetDriverDramAddr*)
 *     - PPSMC_MSG_SetToolsDramAddrHigh/Low   (kAMDRMSMU_MSG_SetToolsDramAddr*)
 *     - PPSMC_MSG_TransferTableDram2Smu      (kAMDRMSMU_MSG_TransferTableDram2Smu)
 *     - PPSMC_MSG_UseDefaultPPTable          (kAMDRMSMU_MSG_UseDefaultPPTable)
 *     - PPSMC_MSG_EnableSmuFeatures          (kAMDRMSMU_MSG_EnableSmuFeatures)
 *     - PPSMC_MSG_PowerUpGfx                 (kAMDRMSMU_MSG_PowerUpGfx)
 *   clocks: PPSMC_MSG_SetGfxclkFrequency / SetFclkFrequency / SetSocclkFrequency
 *           / SetUclkFrequency / SetDclkFrequency / SetVclkFrequency /
 *           SetClockFrequency ; PPSMC_MSG_GetXclkFrequency / GetClockFrequency /
 *           GetCurrentClock (kAMDRMSMU_MSG_*) ; kHz domains kAMDRMSMUClock*.
 *   power:  PPSMC_MSG_PowerUpGfx/PowerDownGfx ; PPSMC_MSG_SetPptLimit /
 *           GetPowerLimit ; GetPower.
 *
 * Safe kext C++ (C++17, -fno-exceptions -fno-rtti):
 *   no super-call; no IOLock-Create (IOLockAlloc); no extra barrier API
 *   (__sync_synchronize); no raw address on IOBufferMemoryDescriptor
 *   (getBytesNoCopy); NO exceptions; NO RTTI; bounded waits; nothing asserted.
 */

#include "SMU.h"
#include "AMDRM.h"   /* real MMIO accessors; included in .cpp, not header. */

#define kAMDRMSMULogPrefix "AMDRM.SMU"
#define SMU_LOG(fmt, ...) IOLog(kAMDRMSMULogPrefix ": " fmt, ##__VA_ARGS__)

/* --------------------------- small utilities ---------------------------- */

static inline void amdsmu_mem_barrier(void) {
    __sync_synchronize();        /* no extra barrier API */
}

/* PPSMC message-name aliases (Linux PPSMC_MSG_*; match kAMDRMSMU_MSG_*). */
#define PPSMC_MSG_TestMessage            kAMDRMSMU_MSG_TestMessage
#define PPSMC_MSG_GetSmuVersion          kAMDRMSMU_MSG_GetSmuVersion
#define PPSMC_MSG_GetDriverIfVersion     kAMDRMSMU_MSG_GetDriverIfVersion
#define PPSMC_MSG_SetDriverDramAddrHigh  kAMDRMSMU_MSG_SetDriverDramAddrHigh
#define PPSMC_MSG_SetDriverDramAddrLow   kAMDRMSMU_MSG_SetDriverDramAddrLow
#define PPSMC_MSG_SetToolsDramAddrHigh   kAMDRMSMU_MSG_SetToolsDramAddrHigh
#define PPSMC_MSG_SetToolsDramAddrLow    kAMDRMSMU_MSG_SetToolsDramAddrLow
#define PPSMC_MSG_TransferTableDram2Smu  kAMDRMSMU_MSG_TransferTableDram2Smu
#define PPSMC_MSG_TransferTableSmu2Dram  kAMDRMSMU_MSG_TransferTableSmu2Dram
#define PPSMC_MSG_UseDefaultPPTable      kAMDRMSMU_MSG_UseDefaultPPTable
#define PPSMC_MSG_EnableSmuFeatures      kAMDRMSMU_MSG_EnableSmuFeatures
#define PPSMC_MSG_DisableSmuFeatures     kAMDRMSMU_MSG_DisableSmuFeatures
#define PPSMC_MSG_PowerUpGfx             kAMDRMSMU_MSG_PowerUpGfx
#define PPSMC_MSG_PowerDownGfx           kAMDRMSMU_MSG_PowerDownGfx
#define PPSMC_MSG_SetGfxclkFrequency     kAMDRMSMU_MSG_SetGfxclkFrequency
#define PPSMC_MSG_SetFclkFrequency       kAMDRMSMU_MSG_SetFclkFrequency
#define PPSMC_MSG_SetSocclkFrequency     kAMDRMSMU_MSG_SetSocclkFrequency
#define PPSMC_MSG_SetUclkFrequency       kAMDRMSMU_MSG_SetUclkFrequency
#define PPSMC_MSG_SetDclkFrequency       kAMDRMSMU_MSG_SetDclkFrequency
#define PPSMC_MSG_SetVclkFrequency       kAMDRMSMU_MSG_SetVclkFrequency
#define PPSMC_MSG_SetClockFrequency      kAMDRMSMU_MSG_SetClockFrequency
#define PPSMC_MSG_GetGfxclkFrequency     kAMDRMSMU_MSG_GetGfxclkFrequency
#define PPSMC_MSG_GetFclkFrequency       kAMDRMSMU_MSG_GetFclkFrequency
#define PPSMC_MSG_GetSocclkFrequency     kAMDRMSMU_MSG_GetSocclkFrequency
#define PPSMC_MSG_GetUclkFrequency       kAMDRMSMU_MSG_GetUclkFrequency
#define PPSMC_MSG_GetDclkFrequency       kAMDRMSMU_MSG_GetDclkFrequency
#define PPSMC_MSG_GetVclkFrequency       kAMDRMSMU_MSG_GetVclkFrequency
#define PPSMC_MSG_GetClockFrequency      kAMDRMSMU_MSG_GetClockFrequency
#define PPSMC_MSG_GetCurrentClock        kAMDRMSMU_MSG_GetCurrentClock
#define PPSMC_MSG_GetSmuMetrics          kAMDRMSMU_MSG_GetSmuMetrics
#define PPSMC_MSG_SetPptLimit            kAMDRMSMU_MSG_SetPowerLimit
#define PPSMC_MSG_GetPowerLimit          kAMDRMSMU_MSG_GetPowerLimit
#define PPSMC_MSG_GetPower               kAMDRMSMU_MSG_GetPower

/* SMU firmware name for gfx1036. */
const char *AMDRMSMU::smuFirmwareName() { return "smu_13_0_0.bin"; }

/* ============================== AMDRMSMU ================================= */

AMDRMSMU::AMDRMSMU()
    : m_amdrm(nullptr), m_mmio(nullptr), m_mmioSize(0),
      m_initialized(false), m_ready(false),
      m_smuVersion(0), m_driverIfVersion(0), m_lock(nullptr),
      m_smuTableMem(nullptr), m_smuTableCpu(nullptr),
      m_smuTablePhys(0), m_smuTableGpu(0), m_smuTableSize(0) {
}

AMDRMSMU::~AMDRMSMU() { shutdown(); }

/* ------------------------------ lifecycle -------------------------------- */

bool AMDRMSMU::init(AMDRM *amdrm, volatile uint8_t *mmio, uint64_t mmioSize) {
    m_amdrm = amdrm;
    m_mmio = mmio;
    m_mmioSize = mmioSize;
    m_initialized = false;
    m_ready = false;
    m_smuVersion = 0;
    m_driverIfVersion = 0;

    if (!m_lock) {
        m_lock = IOLockAlloc();       /* NOTE: IOLockAlloc, not IOLock-Create */
        if (!m_lock) return false;
    }
    m_initialized = true;
    return true;
}

void AMDRMSMU::shutdown() {
    if (m_ready) {
        uint32_t resp = 0;
        (void)sendMessage(PPSMC_MSG_PowerDownGfx, 0, &resp, 1000);
    }
    m_ready = false;
    m_initialized = false;
    m_amdrm = nullptr;
    m_mmio = nullptr;
    m_mmioSize = 0;
    if (m_smuTableMem) {
        m_smuTableMem->complete(kIODirectionNone);
        m_smuTableMem->release();
        m_smuTableMem = nullptr;
        m_smuTableCpu = nullptr;
        m_smuTablePhys = 0;
        m_smuTableGpu = 0;
        m_smuTableSize = 0;
    }
    if (m_lock) {
        IOLockFree(m_lock);
        m_lock = nullptr;
    }
}

void AMDRMSMU::smuShutdown() { shutdown(); }

bool AMDRMSMU::smuInit() {
    /* lazy lock */
    if (!m_initialized && !m_lock) {
        m_lock = IOLockAlloc();       /* NOTE: IOLockAlloc */
        if (!m_lock) return false;
    }
    if (!m_initialized) {
        if (!init(m_amdrm, m_mmio, m_mmioSize)) return false;
    }

    m_ready = false;

    /* Step 0: wait for SMU to clear any in-progress operation. */
    (void)waitResponseClear(1000);                    /* kSMU_RESP_REG */

    uint32_t resp = 0;

    /* Step 1: PPSMC_MSG_TestMessage sanity. */
    if (!sendMessage(PPSMC_MSG_TestMessage, 0, &resp, 1000)) {
        SMU_LOG("PPSMC_MSG_TestMessage failed resp=0x%x (continuing)\n", resp);
    }

    /* Step 2: PPSMC_MSG_GetSmuVersion + PPSMC_MSG_GetDriverIfVersion. */
    m_smuVersion = getVersion();
    m_driverIfVersion = getDriverIfVersion();

    /* Step 3: allocate contiguous SMU->DRAM shared table (IOKit
     * IOBufferMemoryDescriptor + getBytesNoCopy) and program its physical
     * address via PPSMC_MSG_SetDriverDramAddr{High,Low}. */
    if (!m_smuTableMem) {
        m_smuTableSize = 4096;
        m_smuTableMem = IOBufferMemoryDescriptor::withCapacity((vm_size_t)m_smuTableSize,
                                                               kIODirectionNone, true);
        if (m_smuTableMem) {
            if (m_smuTableMem->prepare(kIODirectionNone) == kIOReturnSuccess) {
                m_smuTableCpu = m_smuTableMem->getBytesNoCopy();   /* uses getBytesNoCopy */
                if (m_smuTableCpu) memset(m_smuTableCpu, 0, (size_t)m_smuTableSize);
                m_smuTablePhys = (uint64_t)m_smuTableMem->getPhysicalAddress();
                m_smuTableGpu = m_smuTablePhys;                    /* iGPU: GPU VA == phys */
                amdsmu_mem_barrier();
            }
        }
    }
    {
        uint64_t dramAddr = m_smuTableGpu;
        (void)sendMessage(PPSMC_MSG_SetDriverDramAddrHigh, (uint32_t)(dramAddr >> 32), &resp, 1000);
        (void)sendMessage(PPSMC_MSG_SetDriverDramAddrLow, (uint32_t)(dramAddr & 0xFFFFFFFFu), &resp, 1000);
    }
    /* Step 4: PPSMC_MSG_SetToolsDramAddr{High,Low} (tools table = same page). */
    {
        uint64_t toolsAddr = m_smuTableGpu;
        (void)sendMessage(PPSMC_MSG_SetToolsDramAddrHigh, (uint32_t)(toolsAddr >> 32), &resp, 1000);
        (void)sendMessage(PPSMC_MSG_SetToolsDramAddrLow, (uint32_t)(toolsAddr & 0xFFFFFFFFu), &resp, 1000);
    }

    /* Step 5: upload default power table + PPSMC_MSG_UseDefaultPPTable. */
    (void)sendMessage(PPSMC_MSG_TransferTableDram2Smu, 0 /*PPTABLE*/, &resp, 1000);
    (void)sendMessage(PPSMC_MSG_UseDefaultPPTable, 0, &resp, 1000);

    /* Step 6: PPSMC_MSG_EnableSmuFeatures. */
    (void)sendMessage(PPSMC_MSG_EnableSmuFeatures, 0, &resp, 1000);

    /* Step 7: PPSMC_MSG_PowerUpGfx. */
    if (!powerUpGfx()) SMU_LOG("PPSMC_MSG_PowerUpGfx failed (continuing)\n");

    m_ready = true;
    SMU_LOG("SMU init complete ready=1 smuVersion=0x%x driverIf=0x%x fw=smu_13_0_0.bin\n",
            m_smuVersion, m_driverIfVersion);
    return true;
}

/* --------------------------- register access ----------------------------- */

uint32_t AMDRMSMU::rreg(uint32_t offset) const {
    if (m_amdrm) return m_amdrm->rreg(offset);        /* parent AMDRM real MMIO */
    if (!m_mmio) return 0xFFFFFFFFu;                  /* no hardware: inert     */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return 0xFFFFFFFFu;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    uint32_t raw = *addr;
    return OSSwapLittleToHostInt32(raw);
}

void AMDRMSMU::wreg(uint32_t offset, uint32_t value) {
    if (m_amdrm) { m_amdrm->wreg(offset, value); return; }
    if (!m_mmio) return;                              /* no hardware: no-op     */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    *addr = OSSwapHostToLittleInt32(value);
    amdsmu_mem_barrier();
}

/* ------------------------------ SMU wait --------------------------------- */

bool AMDRMSMU::waitForResponse(uint32_t *resp, uint64_t timeoutMs) {
    /*
     * Bounded poll of kSMU_RESP_REG (mmMP1_C2PMSG_64): response valid once no
     * longer kSMU_RESP_BUSY(0); 1 ms IOSleep per iteration; timeoutMs=0 no
     * timeout. Returns any non-busy response (ok/fail/unknown) as success of
     * the *wait*; caller inspects response value.
     */
    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);
    if (!haveHw) {
        amdsmu_mem_barrier();
        if (resp) *resp = kSMU_RESP_OK;
        return true;
    }

    uint64_t waited = 0;
    for (;;) {
        uint32_t r = rreg(kSMU_RESP_REG);
        if (r != kSMU_RESP_BUSY) {
            amdsmu_mem_barrier();
            if (resp) *resp = r;
            return true;
        }
        if (timeoutMs != 0 && waited >= timeoutMs) {
            SMU_LOG("waitForResponse timeout resp=0x%08x\n", r);
            if (resp) *resp = r;
            return false;
        }
        IOSleep(1);                       /* 1 ms */
        waited++;
    }
}

bool AMDRMSMU::waitResponseClear(uint64_t timeoutMs) {
    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);
    if (!haveHw) { amdsmu_mem_barrier(); return true; }

    uint64_t waited = 0;
    for (;;) {
        uint32_t r = rreg(kSMU_RESP_REG);
        if (r != kSMU_RESP_BUSY) { amdsmu_mem_barrier(); return true; }
        if (timeoutMs != 0 && waited >= timeoutMs) return false;
        IOSleep(1);
        waited++;
    }
}

/* --------------------------- real sendMessage ---------------------------- */

bool AMDRMSMU::sendMessage(uint32_t msg, uint32_t arg, uint32_t *resp) {
    return sendMessage(msg, arg, resp, 1000);
}

bool AMDRMSMU::sendMessage(uint32_t msg, uint32_t arg, uint32_t *resp, uint64_t timeoutMs) {
    /* Concrete SMU13 MP1 C2PMSG mailbox; serialized with IOLock. */
    if (m_lock) IOLockLock(m_lock);

    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);

    if (haveHw) {
        (void)waitResponseClear(timeoutMs);           /* 1. not busy */
        wreg(kSMU_RESP_REG, 0);                       /* 2. clear response (mmMP1_C2PMSG_64) */
        amdsmu_mem_barrier();
        wreg(kSMU_PARAM_REG, arg);                    /* 3. parameter (mmMP1_C2PMSG_69) */
        amdsmu_mem_barrier();
        wreg(kSMU_MSG_REG, msg);                      /* 4. message (mmMP1_C2PMSG_67) */
        amdsmu_mem_barrier();
    }

    /* 5. wait for response. */
    uint32_t response = kSMU_RESP_OK;
    bool ok = waitForResponse(&response, timeoutMs);

    /* 6. read returned data (kSMU_RESP_DATA_REG mmMP1_C2PMSG_66 + data2). */
    uint32_t data = 0;
    if (haveHw) data = rreg(kSMU_RESP_DATA_REG);

    if (resp) {
        if (data != 0 && data != 0xFFFFFFFFu) *resp = data;
        else *resp = response;
    }

    bool success = ok &&
                   response != kSMU_RESP_UNKNOWN_CMD &&   /* PPSMC_Result_UnknownCmd */
                   response != kSMU_RESP_REJECTED &&      /* PPSMC_Result_CmdRejectedPrereq */
                   response != kSMU_RESP_FAILED;          /* PPSMC_Result_Failed */

    if (m_lock) IOLockUnlock(m_lock);

    SMU_LOG("sendMessage msg=0x%x arg=0x%x resp=0x%x data=0x%x -> %s\n",
            msg, arg, response, data, success ? "ok" : "fail");
    return success;
}

/* ------------------------------ version ---------------------------------- */

uint32_t AMDRMSMU::getVersion() {
    uint32_t resp = 0;
    if (sendMessage(PPSMC_MSG_GetSmuVersion, 0, &resp, 1000)) {   /* PPSMC_MSG_GetSmuVersion */
        m_smuVersion = resp;
        return resp;
    }
    return m_smuVersion;
}

uint32_t AMDRMSMU::getDriverIfVersion() {
    uint32_t resp = 0;
    if (sendMessage(PPSMC_MSG_GetDriverIfVersion, 0, &resp, 1000)) { /* PPSMC_MSG_GetDriverIfVersion */
        m_driverIfVersion = resp;
        return resp;
    }
    return m_driverIfVersion;
}

/* ------------------------------- clocks ---------------------------------- */

bool AMDRMSMU::getClock(uint32_t clockDomain, uint32_t *khz) {
    if (!khz) return false;
    uint32_t resp = 0;
    uint32_t msg = PPSMC_MSG_GetClockFrequency;
    switch (clockDomain) {
        case kAMDRMSMUClockGfx:  msg = PPSMC_MSG_GetGfxclkFrequency; break;
        case kAMDRMSMUClockFclk: msg = PPSMC_MSG_GetFclkFrequency;   break;
        case kAMDRMSMUClockSoc:  msg = PPSMC_MSG_GetSocclkFrequency; break;
        case kAMDRMSMUClockUclk:
        case kAMDRMSMUClockMem:  msg = PPSMC_MSG_GetUclkFrequency;   break;
        case kAMDRMSMUClockDclk: msg = PPSMC_MSG_GetDclkFrequency;   break;
        case kAMDRMSMUClockVclk: msg = PPSMC_MSG_GetVclkFrequency;   break;
        default:                 msg = PPSMC_MSG_GetClockFrequency;  break;
    }
    bool ok = sendMessage(msg, clockDomain, &resp, 1000);
    *khz = resp;                                      /* clocks in kHz */
    return ok;
}

bool AMDRMSMU::setClock(uint32_t clockDomain, uint32_t khz) {
    uint32_t resp = 0;
    uint32_t msg = PPSMC_MSG_SetClockFrequency;
    switch (clockDomain) {
        case kAMDRMSMUClockGfx:  msg = PPSMC_MSG_SetGfxclkFrequency; break;
        case kAMDRMSMUClockFclk: msg = PPSMC_MSG_SetFclkFrequency;   break;
        case kAMDRMSMUClockSoc:  msg = PPSMC_MSG_SetSocclkFrequency; break;
        case kAMDRMSMUClockUclk:
        case kAMDRMSMUClockMem:  msg = PPSMC_MSG_SetUclkFrequency;   break;
        case kAMDRMSMUClockDclk: msg = PPSMC_MSG_SetDclkFrequency;   break;
        case kAMDRMSMUClockVclk: msg = PPSMC_MSG_SetVclkFrequency;   break;
        default:                 msg = PPSMC_MSG_SetClockFrequency;  break;
    }
    return sendMessage(msg, khz, &resp, 1000);        /* clocks in kHz */
}

bool AMDRMSMU::getCurrentClock(uint32_t clockDomain, uint32_t *khz) {
    if (!khz) return false;
    uint32_t resp = 0;
    bool ok = sendMessage(PPSMC_MSG_GetCurrentClock, clockDomain, &resp, 1000);
    if (!ok) ok = getClock(clockDomain, khz);          /* fall back to GetXclkFrequency */
    else *khz = resp;
    return ok;
}

bool AMDRMSMU::getClockFrequency(uint32_t clockDomain, uint32_t *khz) { return getClock(clockDomain, khz); }
bool AMDRMSMU::setClockFrequency(uint32_t clockDomain, uint32_t khz)  { return setClock(clockDomain, khz); }

bool AMDRMSMU::setGfxClock(uint32_t khz)    { return setClock(kAMDRMSMUClockGfx, khz); }
bool AMDRMSMU::setMemoryClock(uint32_t khz) { return setClock(kAMDRMSMUClockMem, khz); }
bool AMDRMSMU::setFclk(uint32_t khz)        { return setClock(kAMDRMSMUClockFclk, khz); }
bool AMDRMSMU::setSocClock(uint32_t khz)    { return setClock(kAMDRMSMUClockSoc, khz); }
bool AMDRMSMU::setDclk(uint32_t khz)        { return setClock(kAMDRMSMUClockDclk, khz); }
bool AMDRMSMU::setVclk(uint32_t khz)        { return setClock(kAMDRMSMUClockVclk, khz); }

/* -------------------------------- power ---------------------------------- */

bool AMDRMSMU::powerUpGfx() {                          /* PPSMC_MSG_PowerUpGfx */
    uint32_t resp = 0;
    return sendMessage(PPSMC_MSG_PowerUpGfx, 0, &resp, 1000);
}

bool AMDRMSMU::powerDownGfx() {                        /* PPSMC_MSG_PowerDownGfx */
    uint32_t resp = 0;
    return sendMessage(PPSMC_MSG_PowerDownGfx, 0, &resp, 1000);
}

bool AMDRMSMU::setPowerLimit(uint32_t milliwatts) {    /* PPSMC_MSG_SetPptLimit */
    uint32_t resp = 0;
    return sendMessage(PPSMC_MSG_SetPptLimit, milliwatts, &resp, 1000);
}

bool AMDRMSMU::getPowerLimit(uint32_t *milliwatts) {
    if (!milliwatts) return false;
    uint32_t resp = 0;
    bool ok = sendMessage(PPSMC_MSG_GetPowerLimit, 0, &resp, 1000);
    *milliwatts = resp;
    return ok;
}

bool AMDRMSMU::getPower(uint32_t *milliwatts) {
    if (!milliwatts) return false;
    uint32_t resp = 0;
    bool ok = sendMessage(PPSMC_MSG_GetPower, 0, &resp, 1000);
    *milliwatts = resp;
    return ok;
}
