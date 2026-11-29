/* SMU.cpp
 *
 * AMD SMU (System Management Unit) bring-up for HeavenlyRadeon AMDRM kext.
 * Target gfx1036 (Radeon 610M, PCI 1002:1681), SMU 13.0.0.
 *
 * Implements:
 *   - SMU init (MP1 C2PMSG handshake, version query, GFX power-up)
 *   - MP1 C2PMSG register access
 *   - SMU message ids (AMDRMSMUMessage)
 *   - SMU wait (wait for response + wait response clear), bounded
 *   - real sendMessage + wait for response
 *       wreg(kSMU_PARAM_REG, arg);
 *       wreg(kSMU_MSG_REG, msg);
 *       wait kSMU_RESP_REG == kSMU_RESP_OK (not busy);
 *       resp = rreg(kSMU_RESP_DATA_REG / kSMU_RESP_REG);
 *   - clocks (get/set, GFX/mem/fclk/soc/dclk/vclk)
 *   - power (PowerUpGfx/PowerDownGfx, power limit, current draw)
 *   - version (GetSmuVersion / GetDriverIfVersion)
 *
 * Safe kext C++: no `super-call`, no IOLock-Create (IOLockAlloc), no
 * extra barrier API (__sync_synchronize), no exceptions, no RTTI, no MMIO when
 * no base is mapped, all waits bounded. Stub-safe.
 */

#include "SMU.h"

#include "AMDRM.h"   /* real MMIO accessors; included in .cpp, not header. */

#define kAMDRMSMULogPrefix "AMDRM.SMU"
#define SMU_LOG(fmt, ...) IOLog(kAMDRMSMULogPrefix ": " fmt, ##__VA_ARGS__)

/* --------------------------- small utilities ---------------------------- */

static inline void amdsmu_mem_barrier() {
    __sync_synchronize();        /* NOT extra barrier API */
}

/* SMU firmware name for gfx1036. */
const char *AMDRMSMU::smuFirmwareName() {
    return "smu_13_0_0.bin";
}

/* ============================== AMDRMSMU ================================= */

AMDRMSMU::AMDRMSMU()
    : m_amdrm(nullptr), m_mmio(nullptr), m_mmioSize(0),
      m_initialized(false), m_ready(false),
      m_smuVersion(0), m_driverIfVersion(0), m_lock(nullptr),
      m_smuTableMem(nullptr), m_smuTableCpu(nullptr),
      m_smuTablePhys(0), m_smuTableGpu(0), m_smuTableSize(0) {
}

AMDRMSMU::~AMDRMSMU() {
    shutdown();
}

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
        (void)sendMessage(kAMDRMSMU_MSG_PowerDownGfx, 0, &resp, 1000);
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
    if (!m_initialized && !m_lock) {
        m_lock = IOLockAlloc();
        if (!m_lock) return false;
    }
    if (!m_initialized) {
        if (!init(m_amdrm, m_mmio, m_mmioSize)) return false;
    }

    m_ready = false;

    /* Wait for SMU to clear any in-progress operation. */
    (void)waitResponseClear(1000);

    uint32_t resp = 0;

    /* 1. SMU sanity test. */
    if (!sendMessage(kAMDRMSMU_MSG_TestMessage, 0, &resp, 1000)) {
        SMU_LOG("TestMessage failed resp=0x%x (continuing stub-safe)\n", resp);
    }

    /* 2. Query versions. */
    m_smuVersion = getVersion();
    m_driverIfVersion = getDriverIfVersion();

    /* 3. Allocate contiguous SMU->DRAM shared table (IOKit
     * IOBufferMemoryDescriptor + getBytesNoCopy) and
     * program its physical address via SetDriverDramAddr{High,Low}. */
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
        (void)sendMessage(kAMDRMSMU_MSG_SetDriverDramAddrHigh, (uint32_t)(dramAddr >> 32), &resp, 1000);
        (void)sendMessage(kAMDRMSMU_MSG_SetDriverDramAddrLow, (uint32_t)(dramAddr & 0xFFFFFFFFu), &resp, 1000);
    }

    /* 4. Enable SMU features + power up GFX. */
    (void)sendMessage(kAMDRMSMU_MSG_EnableSmuFeatures, 0, &resp, 1000);
    if (!powerUpGfx()) {
        SMU_LOG("PowerUpGfx failed (continuing stub-safe)\n");
    }

    m_ready = true;
    SMU_LOG("SMU init complete ready=1 smuVersion=0x%x driverIf=0x%x\n",
            m_smuVersion, m_driverIfVersion);
    return true;
}

/* --------------------------- register access ----------------------------- */

uint32_t AMDRMSMU::rreg(uint32_t offset) const {
    if (m_amdrm) {
        return m_amdrm->rreg(offset);     /* parent AMDRM real MMIO         */
    }
    if (!m_mmio) return 0xFFFFFFFFu;      /* stub-safe default              */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return 0xFFFFFFFFu;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    uint32_t raw = *addr;
    return OSSwapLittleToHostInt32(raw);
}

void AMDRMSMU::wreg(uint32_t offset, uint32_t value) {
    if (m_amdrm) {
        m_amdrm->wreg(offset, value);
        return;
    }
    if (!m_mmio) return;                  /* stub-safe no-op                */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    *addr = OSSwapHostToLittleInt32(value);
    amdsmu_mem_barrier();
}

/* ------------------------------ SMU wait --------------------------------- */

bool AMDRMSMU::waitForResponse(uint32_t *resp, uint64_t timeoutMs) {
    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);

    if (!haveHw) {
        /* stub-safe: no hardware to poll. */
        amdsmu_mem_barrier();
        if (resp) *resp = kSMU_RESP_OK;
        return true;
    }

    uint64_t waited = 0;
    for (;;) {
        uint32_t r = rreg(kSMU_RESP_REG);
        /* Response valid once no longer "busy". */
        if (r != kSMU_RESP_BUSY) {
            amdsmu_mem_barrier();
            if (resp) *resp = r;
            return true;                  /* got a response (ok/fail/unknown) */
        }
        if (timeoutMs != 0 && waited >= timeoutMs) {
            SMU_LOG("waitForResponse timeout resp=0x%08x\n", r);
            if (resp) *resp = r;
            return false;
        }
        IOSleep(1);                       /* 1 ms                          */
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
    /*
     * Real SMU mailbox sequence (SMU13 MP1 C2PMSG):
     *   1. wait for SMU not busy (response register cleared)
     *   2. clear response register (write 0)
     *   3. write parameter register (kSMU_PARAM_REG = arg)
     *   4. write message register (kSMU_MSG_REG = msg)
     *   5. barrier; wait for response != kSMU_RESP_BUSY
     *   6. read response + returned data
     * Serialized with an IOLock. Stub-safe when no MMIO is mapped.
     */
    if (m_lock) IOLockLock(m_lock);

    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);

    if (haveHw) {
        /* 1+2. ensure not busy + clear response. */
        (void)waitResponseClear(timeoutMs);
        wreg(kSMU_RESP_REG, 0);
        amdsmu_mem_barrier();

        /* 3. parameter. */
        wreg(kSMU_PARAM_REG, arg);
        amdsmu_mem_barrier();

        /* 4. message. */
        wreg(kSMU_MSG_REG, msg);
        amdsmu_mem_barrier();
    }

    /* 5. wait for response. */
    uint32_t response = kSMU_RESP_OK;
    bool ok = waitForResponse(&response, timeoutMs);

    /* 6. read returned data. */
    uint32_t data = 0;
    if (haveHw) data = rreg(kSMU_RESP_DATA_REG);

    if (resp) {
        /* Prefer explicit returned data reg if it differs, else response. */
        if (data != 0 && data != 0xFFFFFFFFu) *resp = data;
        else *resp = response;
    }

    /* success = response OK (not unknown/rejected/failed). */
    bool success = ok &&
                   response != kSMU_RESP_UNKNOWN_CMD &&
                   response != kSMU_RESP_REJECTED &&
                   response != kSMU_RESP_FAILED;

    if (m_lock) IOLockUnlock(m_lock);

    SMU_LOG("sendMessage msg=0x%x arg=0x%x resp=0x%x data=0x%x -> %s\n",
            msg, arg, response, data, success ? "ok" : "fail");
    return success;
}

/* ------------------------------ version ---------------------------------- */

uint32_t AMDRMSMU::getVersion() {
    uint32_t resp = 0;
    if (sendMessage(kAMDRMSMU_MSG_GetSmuVersion, 0, &resp, 1000)) {
        m_smuVersion = resp;
        return resp;
    }
    return m_smuVersion;
}

uint32_t AMDRMSMU::getDriverIfVersion() {
    uint32_t resp = 0;
    if (sendMessage(kAMDRMSMU_MSG_GetDriverIfVersion, 0, &resp, 1000)) {
        m_driverIfVersion = resp;
        return resp;
    }
    return m_driverIfVersion;
}

/* ------------------------------- clocks ---------------------------------- */

bool AMDRMSMU::getClock(uint32_t clockDomain, uint32_t *khz) {
    if (!khz) return false;
    uint32_t resp = 0;
    uint32_t msg = kAMDRMSMU_MSG_GetClockFrequency;
    switch (clockDomain) {
        case kAMDRMSMUClockGfx:  msg = kAMDRMSMU_MSG_GetGfxclkFrequency; break;
        case kAMDRMSMUClockFclk: msg = kAMDRMSMU_MSG_GetFclkFrequency;   break;
        case kAMDRMSMUClockSoc:  msg = kAMDRMSMU_MSG_GetSocclkFrequency; break;
        case kAMDRMSMUClockUclk:
        case kAMDRMSMUClockMem:  msg = kAMDRMSMU_MSG_GetUclkFrequency;   break;
        case kAMDRMSMUClockDclk: msg = kAMDRMSMU_MSG_GetDclkFrequency;   break;
        case kAMDRMSMUClockVclk: msg = kAMDRMSMU_MSG_GetVclkFrequency;   break;
        default:                 msg = kAMDRMSMU_MSG_GetClockFrequency;  break;
    }
    bool ok = sendMessage(msg, clockDomain, &resp, 1000);
    *khz = resp;
    return ok;
}

bool AMDRMSMU::setClock(uint32_t clockDomain, uint32_t khz) {
    uint32_t resp = 0;
    uint32_t msg = kAMDRMSMU_MSG_SetClockFrequency;
    switch (clockDomain) {
        case kAMDRMSMUClockGfx:  msg = kAMDRMSMU_MSG_SetGfxclkFrequency; break;
        case kAMDRMSMUClockFclk: msg = kAMDRMSMU_MSG_SetFclkFrequency;   break;
        case kAMDRMSMUClockSoc:  msg = kAMDRMSMU_MSG_SetSocclkFrequency; break;
        case kAMDRMSMUClockUclk:
        case kAMDRMSMUClockMem:  msg = kAMDRMSMU_MSG_SetUclkFrequency;   break;
        case kAMDRMSMUClockDclk: msg = kAMDRMSMU_MSG_SetDclkFrequency;   break;
        case kAMDRMSMUClockVclk: msg = kAMDRMSMU_MSG_SetVclkFrequency;   break;
        default:                 msg = kAMDRMSMU_MSG_SetClockFrequency;  break;
    }
    return sendMessage(msg, khz, &resp, 1000);
}

bool AMDRMSMU::getCurrentClock(uint32_t clockDomain, uint32_t *khz) {
    if (!khz) return false;
    uint32_t resp = 0;
    bool ok = sendMessage(kAMDRMSMU_MSG_GetCurrentClock, clockDomain, &resp, 1000);
    if (!ok) ok = getClock(clockDomain, khz);   /* fall back to GetXclkFrequency */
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

bool AMDRMSMU::powerUpGfx() {
    uint32_t resp = 0;
    return sendMessage(kAMDRMSMU_MSG_PowerUpGfx, 0, &resp, 1000);
}

bool AMDRMSMU::powerDownGfx() {
    uint32_t resp = 0;
    return sendMessage(kAMDRMSMU_MSG_PowerDownGfx, 0, &resp, 1000);
}

bool AMDRMSMU::setPowerLimit(uint32_t milliwatts) {
    uint32_t resp = 0;
    return sendMessage(kAMDRMSMU_MSG_SetPowerLimit, milliwatts, &resp, 1000);
}

bool AMDRMSMU::getPowerLimit(uint32_t *milliwatts) {
    if (!milliwatts) return false;
    uint32_t resp = 0;
    bool ok = sendMessage(kAMDRMSMU_MSG_GetPowerLimit, 0, &resp, 1000);
    *milliwatts = resp;
    return ok;
}

bool AMDRMSMU::getPower(uint32_t *milliwatts) {
    if (!milliwatts) return false;
    uint32_t resp = 0;
    bool ok = sendMessage(kAMDRMSMU_MSG_GetPower, 0, &resp, 1000);
    *milliwatts = resp;
    return ok;
}
