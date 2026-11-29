/* SMU.h
 *
 * AMD SMU (System Management Unit) bring-up for HeavenlyRadeon AMDRM kext.
 *
 * Target: AMD Radeon 610M, gfx1036 (RDNA2 iGPU, PCI 1002:1681).
 * Firmware: smu_13_0_0.bin (SMU 13.0.0); SMU register interface is MP1
 * C2PMSG mailbox (realistic gfx1036 names mirroring Linux amdgpu smu_v13_0).
 *
 * Pulls in AMDRM.h and adds SMU-specific symbols; shared names are
 * #ifndef-guarded. Safe kext C++: no `super-call`, no
 * IOLock-Create (IOLockAlloc), no extra barrier API (__sync_synchronize), no
 * exceptions, no RTTI, no MMIO when no base is mapped, bounded waits.
 */
#ifndef AMDRM_SMU_H
#define AMDRM_SMU_H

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

/* Pull in AMDRM.h first so shared MP1 names are already defined; additions
 * below are #ifndef-guarded. Include order safe. */
#include "AMDRM.h"

class AMDRM; /* forward kept for clarity (AMDRM.h also declares it). */

/* ======================================================================= */
/* MP1 C2PMSG registers (gfx1036 SMU 13.0.0; realistic names).              */
/* ======================================================================= */

#ifndef mmMP1_C2PMSG_64
#define mmMP1_C2PMSG_64   0x0290u   /* SMU response register                */
#endif
#ifndef mmMP1_C2PMSG_65
#define mmMP1_C2PMSG_65   0x0294u
#endif
#ifndef mmMP1_C2PMSG_66
#define mmMP1_C2PMSG_66   0x0298u   /* SMU returned data                    */
#endif
#ifndef mmMP1_C2PMSG_67
#define mmMP1_C2PMSG_67   0x029Cu   /* SMU message register                 */
#endif
#ifndef mmMP1_C2PMSG_68
#define mmMP1_C2PMSG_68   0x02A0u
#endif
#ifndef mmMP1_C2PMSG_69
#define mmMP1_C2PMSG_69   0x02A4u   /* SMU parameter register               */
#endif
#ifndef mmMP1_C2PMSG_70
#define mmMP1_C2PMSG_70   0x02A8u
#endif
#ifndef mmMP1_C2PMSG_71
#define mmMP1_C2PMSG_71   0x02ACu
#endif
#ifndef mmMP1_C2PMSG_90
#define mmMP1_C2PMSG_90   0x02B0u
#endif
#ifndef mmMP1_C2PMSG_91
#define mmMP1_C2PMSG_91   0x02B4u
#endif
#ifndef mmMP1_C2PMSG_98
#define mmMP1_C2PMSG_98   0x02B8u
#endif

/* Realistic alias names used by Linux amdgpu smu_v13_0. */
#define kSMU_RESP_REG          mmMP1_C2PMSG_64   /* SMU_FW_RESPONSE_REG    */
#define kSMU_MSG_REG           mmMP1_C2PMSG_67   /* message register       */
#define kSMU_PARAM_REG         mmMP1_C2PMSG_69   /* parameter register     */
#define kSMU_RESP_DATA_REG     mmMP1_C2PMSG_66   /* returned data register */
#define kSMU_RESP_DATA2_REG    mmMP1_C2PMSG_98
/* alternate SMU13 register set seen on some gfx103x parts */
#define kSMU_MSG_REG_ALT       mmMP1_C2PMSG_90
#define kSMU_RESP_REG_ALT      mmMP1_C2PMSG_90

/* SMU response values (match AMDRM.h names where present). */
#ifndef kSMU_RESP_OK
#define kSMU_RESP_OK           1u
#endif
#ifndef kSMU_RESP_BUSY
#define kSMU_RESP_BUSY         0u
#endif
#ifndef kSMU_RESP_REJECTED
#define kSMU_RESP_REJECTED     0xFFu   /* PPSMC_Result_CmdRejectedPrereq   */
#endif
#ifndef kSMU_RESP_UNKNOWN_CMD
#define kSMU_RESP_UNKNOWN_CMD  0xFEu   /* PPSMC_Result_UnknownCmd          */
#endif
#define kSMU_RESP_FAILED       0xFFFFFFFFu /* PPSMC_Result_Failed           */

/* ======================================================================= */
/* SMU message ids (realistic SMU13 PPSMC_MSG_* / SMU_MSG_* names).         */
/* Values are stub-safe ordinals; not asserted against silicon.             */
/* ======================================================================= */

enum AMDRMSMUMessage : uint32_t {
    kAMDRMSMU_MSG_TestMessage           = 1,   /* PPSMC_MSG_TestMessage     */
    kAMDRMSMU_MSG_GetSmuVersion         = 2,   /* PPSMC_MSG_GetSmuVersion   */
    kAMDRMSMU_MSG_GetDriverIfVersion    = 3,   /* PPSMC_MSG_GetDriverIfVersion */
    kAMDRMSMU_MSG_SetDriverDramAddrHigh = 4,
    kAMDRMSMU_MSG_SetDriverDramAddrLow  = 5,
    kAMDRMSMU_MSG_SetToolsDramAddrHigh  = 6,
    kAMDRMSMU_MSG_SetToolsDramAddrLow   = 7,
    kAMDRMSMU_MSG_TransferTableDram2Smu = 8,
    kAMDRMSMU_MSG_TransferTableSmu2Dram = 9,
    kAMDRMSMU_MSG_UseDefaultPPTable     = 10,
    kAMDRMSMU_MSG_EnableSmuFeatures     = 11,  /* PPSMC_MSG_EnableSmuFeatures  */
    kAMDRMSMU_MSG_DisableSmuFeatures    = 12,  /* PPSMC_MSG_DisableSmuFeatures */
    kAMDRMSMU_MSG_PowerUpGfx            = 13,  /* PPSMC_MSG_PowerUpGfx         */
    kAMDRMSMU_MSG_PowerDownGfx          = 14,  /* PPSMC_MSG_PowerDownGfx       */
    kAMDRMSMU_MSG_PowerUpVcn            = 15,
    kAMDRMSMU_MSG_PowerDownVcn          = 16,
    kAMDRMSMU_MSG_PowerUpJpeg           = 17,
    kAMDRMSMU_MSG_PowerDownJpeg         = 18,
    kAMDRMSMU_MSG_SetGfxclkFrequency    = 19,  /* PPSMC_MSG_SetGfxclkFrequency */
    kAMDRMSMU_MSG_SetFclkFrequency      = 20,  /* PPSMC_MSG_SetFclkFrequency   */
    kAMDRMSMU_MSG_SetSocclkFrequency    = 21,
    kAMDRMSMU_MSG_SetUclkFrequency      = 22,
    kAMDRMSMU_MSG_SetDclkFrequency      = 23,
    kAMDRMSMU_MSG_SetVclkFrequency      = 24,
    kAMDRMSMU_MSG_GetGfxclkFrequency    = 25,  /* PPSMC_MSG_GetGfxclkFrequency */
    kAMDRMSMU_MSG_GetFclkFrequency      = 26,  /* PPSMC_MSG_GetFclkFrequency   */
    kAMDRMSMU_MSG_GetSocclkFrequency    = 27,
    kAMDRMSMU_MSG_GetUclkFrequency      = 28,
    kAMDRMSMU_MSG_GetDclkFrequency      = 29,
    kAMDRMSMU_MSG_GetVclkFrequency      = 30,
    kAMDRMSMU_MSG_GetCurrentClock       = 31,
    kAMDRMSMU_MSG_SetClockFrequency     = 32,
    kAMDRMSMU_MSG_GetClockFrequency     = 33,
    kAMDRMSMU_MSG_GetSmuMetrics         = 34,  /* PPSMC_MSG_GetSmuMetrics      */
    kAMDRMSMU_MSG_GetPower              = 35,
    kAMDRMSMU_MSG_SetPowerLimit         = 36,  /* PPSMC_MSG_SetPptLimit        */
    kAMDRMSMU_MSG_GetPowerLimit         = 37,
    kAMDRMSMU_MSG_SetWorkloadMask       = 38,  /* PPSMC_MSG_SetWorkloadMask    */
    kAMDRMSMU_MSG_GetWorkloadMask       = 39,
    kAMDRMSMU_MSG_Max                   = 40,
};

/* SMU clock domains (realistic; stub-safe ordinals). */
enum AMDRMSMUClock : uint32_t {
    kAMDRMSMUClockGfx    = 0,   /* GFXCLK  */
    kAMDRMSMUClockSoc    = 1,   /* SOCCLK  */
    kAMDRMSMUClockFclk   = 2,   /* FCLK    */
    kAMDRMSMUClockUclk   = 3,   /* UCLK    */
    kAMDRMSMUClockMem    = 4,   /* MEMCLK  */
    kAMDRMSMUClockDclk   = 5,   /* DCLK    */
    kAMDRMSMUClockVclk   = 6,   /* VCLK    */
    kAMDRMSMUClockMax    = 7,
};

/* ======================================================================= */
/* SMU class.                                                              */
/* ======================================================================= */

class AMDRMSMU {
public:
    AMDRMSMU();
    ~AMDRMSMU();

    /* ---- lifecycle ---- */
    bool init(AMDRM *amdrm = nullptr,
              volatile uint8_t *mmio = nullptr,
              uint64_t mmioSize = 0);
    bool smuInit();                 /* full SMU init                        */
    void shutdown();
    void smuShutdown();
    bool smuIsReady() const { return m_ready; }

    /* ---- register access (stub-safe) ---- */
    uint32_t rreg(uint32_t offset) const;
    void     wreg(uint32_t offset, uint32_t value);

    /* ---- real SMU message: send + wait for response ---- */
    bool sendMessage(uint32_t msg, uint32_t arg, uint32_t *resp);
    bool sendMessage(uint32_t msg, uint32_t arg, uint32_t *resp, uint64_t timeoutMs);
    bool smuSendMessage(uint32_t msg, uint32_t arg, uint32_t *resp) { return sendMessage(msg, arg, resp); }
    bool smuSendMessage(uint32_t msg, uint32_t arg, uint32_t *resp, uint64_t timeoutMs) { return sendMessage(msg, arg, resp, timeoutMs); }

    /* ---- SMU wait ---- */
    bool waitForResponse(uint32_t *resp, uint64_t timeoutMs = 1000);  /* SMU wait */
    bool waitResponseClear(uint64_t timeoutMs = 1000);                /* clear busy */
    bool smuWait(uint64_t timeoutMs = 1000) { return waitForResponse(nullptr, timeoutMs); }

    /* ---- version ---- */
    uint32_t getVersion();          /* PPSMC_MSG_GetSmuVersion               */
    uint32_t getSmuVersion() { return getVersion(); }
    uint32_t getDriverIfVersion();  /* PPSMC_MSG_GetDriverIfVersion          */

    /* ---- clocks ---- */
    bool getClock(uint32_t clockDomain, uint32_t *khz);      /* read kHz      */
    bool setClock(uint32_t clockDomain, uint32_t khz);       /* write kHz     */
    bool getCurrentClock(uint32_t clockDomain, uint32_t *khz);
    bool getClockFrequency(uint32_t clockDomain, uint32_t *khz);
    bool setClockFrequency(uint32_t clockDomain, uint32_t khz);
    bool setGfxClock(uint32_t khz);                          /* GFXCLK        */
    bool setMemoryClock(uint32_t khz);                       /* UCLK/MEMCLK   */
    bool setFclk(uint32_t khz);                              /* FCLK          */
    bool setSocClock(uint32_t khz);                          /* SOCCLK        */
    bool setDclk(uint32_t khz);                              /* DCLK          */
    bool setVclk(uint32_t khz);                              /* VCLK          */

    /* ---- power ---- */
    bool powerUpGfx();              /* PPSMC_MSG_PowerUpGfx                  */
    bool powerDownGfx();            /* PPSMC_MSG_PowerDownGfx                */
    bool powerUp()    { return powerUpGfx(); }
    bool powerDown()  { return powerDownGfx(); }
    bool setPowerLimit(uint32_t milliwatts);   /* PPSMC_MSG_SetPptLimit      */
    bool getPowerLimit(uint32_t *milliwatts);
    bool getPower(uint32_t *milliwatts);       /* current draw (mW)          */

    /* ---- SMU firmware ---- */
    static const char *smuFirmwareName();      /* "smu_13_0_0.bin"           */

private:
    AMDRM            *m_amdrm;
    volatile uint8_t *m_mmio;
    uint64_t          m_mmioSize;

    bool              m_initialized;
    bool              m_ready;
    uint32_t          m_smuVersion;
    uint32_t          m_driverIfVersion;

    IOLock           *m_lock;        /* serialize SMU mailbox (IOLockAlloc) */

    /* SMU->DRAM shared table (contiguous DMA; IOKit). */
    IOBufferMemoryDescriptor *m_smuTableMem;
    void             *m_smuTableCpu;  /* getBytesNoCopy                      */
    uint64_t          m_smuTablePhys; /* physical address                    */
    uint64_t          m_smuTableGpu;  /* GPU VA (iGPU: == phys)              */
    uint64_t          m_smuTableSize;
};

#endif /* AMDRM_SMU_H */
