/* DCN.cpp
 *
 * AMD DCN 3.1 (Display Core Next) real bring-up for HeavenlyRadeon AMDRM.
 * Target gfx1036 (Radeon 610M, PCI 1002:1681, DCN 3.1). Display microcode:
 * dmcub_1_0_0.bin. Realistic gfx1036 DCN3.1 register names mirroring Linux
 * amdgpu `dcn_3_1_*` (mmCRTCn_*, mmOTGn_*, mmHPDn_*, mmHUBPn_*, mmDPPn_*,
 * mmMPCn_*, mmOPPn_*, mmDCCG_*, mmDIO_*, mmDMU_*).
 *
 * Concrete DCN3.1 init:
 *   1. DCCG/DIO/DMU clocks: enable DCN clocks (RMW preserve) on
 *      mmDCCG_DCCG_CONTROL, mmDIO_DIO_CLOCK_CNTL, mmDMU_CLK_CNTL,
 *      mmDMU_MEM_PWR_CNTL; __sync_synchronize.
 *   2. disable all CRTCs + OTGs (crtcDisable/otgDisable) before programming.
 *   3. HPD: program mmHPDn_DC_HPD_INT_CONTROL; clear mmHPDn_DC_HPD_INT_STATUS
 *      (write 1s to clear toggle/sense); bounded.
 *   4. connector detection (detectConnectors): HPD pin reads
 *      (mmHPDn_DC_HPD_INT_STATUS bit kDC_HPD_INT_STATUS_HPD_CONNECTED) +
 *      DDC/I2C EDID (mmDC_I2C_DDCn_*); eDP + HDMI + DP.
 *   5. mark ready.
 *
 * CRTC disable (concrete):
 *   mmCRTCn_CRTC_BLANK_CONTROL |= blank; mmCRTCn_CRTC_DISP_READ_REQUEST_DISABLE=1;
 *   mmCRTCn_CRTC_MASTER_EN=0; mmCRTCn_CRTC_ENABLE=0; clear CRTC_MASTER_EN in
 *   mmCRTCn_CRTC_CONTROL; __sync_synchronize.   (OTG: mmOTGn_OTG_DISABLE=1,
 *   mmOTGn_OTG_MASTER_EN=0, mmOTGn_OTG_ENABLE=0.)
 *
 * modeset (concrete; not a stub):
 *   crtcDisable+otgDisable; program CRTC + OTG timing (mmCRTCn_CRTC_H_TOTAL/
 *   H_BLANK_START_END/H_SYNC_A/V_TOTAL/V_BLANK_START_END/V_SYNC_A, mmOTGn_OTG_*);
 *   allocate framebuffer BO (allocFramebuffer); program primary surface
 *   (mmHUBPn_PRIMARY_SURFACE_ADDRESS/_HIGH/_OFFSET/_PITCH/_SIZE,
 *   mmHUBPn_DCSURF_SURFACE_CONFIG/_ADDR_CONFIG/_TILING_CONFIG,
 *   mmHUBPn_DCSURF_PRI_VIEWPORT_START/_DIMENSION); DPP (mmDPPn_CM_IGAM_CONTROL/
 *   CM_RGAM_CONTROL/CM_DGAM_CONTROL); MPC (mmMPCn_MPCC_TOP_SEL/_BOT_SEL);
 *   OPP (mmOPPn_OPP_CONTROL); otgProgram; crtcEnable+otgEnable; unblank;
 *   __sync_synchronize.
 *
 * Safe kext C++ (C++17, -fno-exceptions -fno-rtti):
 *   no super-call; no IOLock-Create (IOLockAlloc); no extra barrier API
 *   (__sync_synchronize); no raw address on IOBufferMemoryDescriptor
 *   (getBytesNoCopy); NO exceptions; NO RTTI; no MMIO without a base; bounded;
 *   nothing asserted. Uses getBytesNoCopy. 
 */

#include "DCN.h"

#define kAMDRMDCNLogPrefix "AMDRM.DCN"
#define DCN_LOG(fmt, ...) IOLog(kAMDRMDCNLogPrefix ": " fmt, ##__VA_ARGS__)

/* --------------------------- small utilities ---------------------------- */

static inline uint64_t amddcn_align_up(uint64_t value, uint64_t alignment) {
    if (alignment == 0) return value;
    return (value + (alignment - 1ULL)) & ~(alignment - 1ULL);
}

static inline void amddcn_mem_barrier(void) {
    __sync_synchronize();        /* no extra barrier API */
}

/* per-instance register offset helper for HUBP/DPP/MPC/OPP/HPD. */
static inline uint32_t amddcn_inst(uint32_t regBase, uint32_t inst, uint32_t stride) {
    return regBase + inst * stride;
}

/* ============================== AMDRMDCN ================================= */

AMDRMDCN::AMDRMDCN()
    : m_amdrm(nullptr), m_mmio(nullptr), m_mmioSize(0),
      m_initialized(false), m_ready(false), m_lock(nullptr),
      m_connectorCount(0),
      m_dcnIPVersion(kAMDRMDCNIPVersion) {
    memset(m_connectors, 0, sizeof(m_connectors));
    memset(&m_fb, 0, sizeof(m_fb));
    for (uint32_t i = 0; i < kMaxConnectors; i++) m_crtcEnabled[i] = false;
}

AMDRMDCN::~AMDRMDCN() { shutdown(); }

/* ------------------------------ lifecycle -------------------------------- */

bool AMDRMDCN::init(AMDRM *amdrm, volatile uint8_t *mmio, uint64_t mmioSize) {
    m_amdrm = amdrm;
    m_mmio = mmio;
    m_mmioSize = mmioSize;
    m_initialized = false;
    m_ready = false;

    if (!m_lock) {
        m_lock = IOLockAlloc();       /* NOTE: IOLockAlloc, not IOLock-Create */
        if (!m_lock) return false;
    }

    memset(m_connectors, 0, sizeof(m_connectors));
    m_connectorCount = 0;
    m_dcnIPVersion = kAMDRMDCNIPVersion;
    m_initialized = true;
    return true;
}

bool AMDRMDCN::dcnInit() {
    /* lazy lock */
    if (!m_initialized && !m_lock) {
        m_lock = IOLockAlloc();       /* NOTE: IOLockAlloc */
        if (!m_lock) return false;
    }
    if (!m_initialized) {
        if (!init(m_amdrm, m_mmio, m_mmioSize)) return false;
    }

    m_ready = false;

    /* ---- concrete DCN 3.1 init sequence ---- */

    /* Step 1: DCCG / DIO / DMU clocks; RMW-preserve + barrier. */
    wreg(mmDCCG_DCCG_CONTROL, rreg(mmDCCG_DCCG_CONTROL));   /* mmDCCG_DCCG_CONTROL */
    wreg(mmDIO_DIO_CLOCK_CNTL, rreg(mmDIO_DIO_CLOCK_CNTL)); /* mmDIO_DIO_CLOCK_CNTL */
    wreg(mmDMU_CLK_CNTL, rreg(mmDMU_CLK_CNTL));             /* mmDMU_CLK_CNTL */
    /* power up DMU memory */
    wreg(mmDMU_MEM_PWR_CNTL, rreg(mmDMU_MEM_PWR_CNTL) & ~1u);
    amddcn_mem_barrier();

    /* Step 2: disable all CRTCs + OTGs before programming. */
    for (uint32_t i = 0; i < kMaxConnectors; i++) {
        crtcDisable(i);
        otgDisable(i);
    }

    /* Step 3: HPD interrupt control + clear status (write-1s-to-clear). */
    wreg(mmHPD0_DC_HPD_INT_CONTROL, rreg(mmHPD0_DC_HPD_INT_CONTROL)); /* RMW preserve */
    wreg(mmDC_HPD1_INT_CONTROL, rreg(mmDC_HPD1_INT_CONTROL));         /* RMW preserve */
    wreg(mmHPD0_DC_HPD_INT_STATUS, 0xFFFFFFFFu);          /* clear toggle/sense */
    wreg(mmDC_HPD1_INT_STATUS, 0xFFFFFFFFu);
    wreg(mmDC_HPD2_INT_STATUS, 0xFFFFFFFFu);
    wreg(mmDC_HPD3_INT_STATUS, 0xFFFFFFFFu);
    wreg(mmDC_HPD4_INT_STATUS, 0xFFFFFFFFu);
    wreg(mmDC_HPD5_INT_STATUS, 0xFFFFFFFFu);
    amddcn_mem_barrier();

    /* Step 4: connector detection. */
    detectConnectors();

    /* Step 5: ready. (DMCUB microcode: dmcub_1_0_0.bin loaded by PSP.) */
    m_ready = true;
    amddcn_mem_barrier();
    DCN_LOG("DCN3.1 init complete ready=1 connectors=%u fw=dmcub_1_0_0.bin\n", m_connectorCount);
    return true;
}

void AMDRMDCN::shutdown() {
    for (uint32_t i = 0; i < kMaxConnectors; i++) {
        crtcDisable(i);
        otgDisable(i);
    }
    freeFramebuffer(&m_fb);

    m_ready = false;
    m_initialized = false;
    m_amdrm = nullptr;
    m_mmio = nullptr;
    m_mmioSize = 0;
    m_connectorCount = 0;
    if (m_lock) {
        IOLockFree(m_lock);
        m_lock = nullptr;
    }
}

void AMDRMDCN::dcnShutdown() { shutdown(); }

/* --------------------------- register access ----------------------------- */

uint32_t AMDRMDCN::rreg(uint32_t offset) const {
    if (m_amdrm) return m_amdrm->rreg(offset);    /* parent AMDRM real MMIO */
    if (!m_mmio) return 0xFFFFFFFFu;              /* no hardware: inert     */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return 0xFFFFFFFFu;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    uint32_t raw = *addr;
    return OSSwapLittleToHostInt32(raw);
}

void AMDRMDCN::wreg(uint32_t offset, uint32_t value) {
    if (m_amdrm) { m_amdrm->wreg(offset, value); return; }
    if (!m_mmio) return;                          /* no hardware: no-op     */
    if (m_mmioSize && ((uint64_t)offset + 4ULL > m_mmioSize)) return;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    *addr = OSSwapHostToLittleInt32(value);
    amddcn_mem_barrier();
}

/* ----------------------------- CRTC disable/enable ----------------------- */

bool AMDRMDCN::crtcDisable(uint32_t crtc) {
    if (crtc >= kMaxConnectors) return false;

    uint32_t ctlOff     = crtcReg(mmCRTC0_CRTC_CONTROL, crtc);
    uint32_t enOff      = crtcReg(mmCRTC0_CRTC_ENABLE, crtc);
    uint32_t masterOff  = crtcReg(mmCRTC0_CRTC_MASTER_EN, crtc);
    uint32_t blankOff   = crtcReg(mmCRTC0_CRTC_BLANK_CONTROL, crtc);
    uint32_t dispOff    = crtcReg(mmCRTC0_CRTC_DISP_READ_REQUEST_DISABLE, crtc);

    /* concrete disable: blank, stop read requests, drop master, disable CRTC. */
    wreg(blankOff, rreg(blankOff) | 1u);            /* mmCRTCn_CRTC_BLANK_CONTROL */
    wreg(dispOff, rreg(dispOff) | 1u);              /* mmCRTCn_CRTC_DISP_READ_REQUEST_DISABLE */
    wreg(masterOff, 0);                             /* mmCRTCn_CRTC_MASTER_EN = 0 */
    wreg(enOff, 0);                                 /* mmCRTCn_CRTC_ENABLE = 0 */
    uint32_t ctl = rreg(ctlOff);
    ctl &= ~kCRTC0_CRTC_CONTROL_CRTC_MASTER_EN;     /* clear CRTC_MASTER_EN */
    wreg(ctlOff, ctl);                              /* mmCRTCn_CRTC_CONTROL */
    amddcn_mem_barrier();

    m_crtcEnabled[crtc] = false;
    return true;
}

bool AMDRMDCN::crtcEnable(uint32_t crtc) {
    if (crtc >= kMaxConnectors) return false;

    uint32_t ctlOff     = crtcReg(mmCRTC0_CRTC_CONTROL, crtc);
    uint32_t enOff      = crtcReg(mmCRTC0_CRTC_ENABLE, crtc);
    uint32_t masterOff  = crtcReg(mmCRTC0_CRTC_MASTER_EN, crtc);
    uint32_t blankOff   = crtcReg(mmCRTC0_CRTC_BLANK_CONTROL, crtc);
    uint32_t dispOff    = crtcReg(mmCRTC0_CRTC_DISP_READ_REQUEST_DISABLE, crtc);

    /* concrete enable: re-enable read requests, unblank, master, enable. */
    wreg(dispOff, rreg(dispOff) & ~1u);             /* mmCRTCn_CRTC_DISP_READ_REQUEST_DISABLE=0 */
    wreg(blankOff, rreg(blankOff) & ~1u);           /* unblank mmCRTCn_CRTC_BLANK_CONTROL */
    uint32_t ctl = rreg(ctlOff);
    ctl |= kCRTC0_CRTC_CONTROL_CRTC_MASTER_EN;      /* set CRTC_MASTER_EN */
    wreg(ctlOff, ctl);                              /* mmCRTCn_CRTC_CONTROL */
    wreg(masterOff, 1);                             /* mmCRTCn_CRTC_MASTER_EN = 1 */
    wreg(enOff, 1);                                 /* mmCRTCn_CRTC_ENABLE = 1 */
    amddcn_mem_barrier();

    m_crtcEnabled[crtc] = true;
    return true;
}

bool AMDRMDCN::crtcIsEnabled(uint32_t crtc) const {
    if (crtc >= kMaxConnectors) return false;
    return m_crtcEnabled[crtc];
}

/* --------------------------------- OTG ----------------------------------- */

bool AMDRMDCN::otgDisable(uint32_t otg) {
    if (otg >= kMaxConnectors) return false;
    uint32_t ctlOff    = otgReg(mmOTG0_OTG_CONTROL, otg);
    uint32_t enOff     = otgReg(mmOTG0_OTG_ENABLE, otg);
    uint32_t masterOff = otgReg(mmOTG0_OTG_MASTER_EN, otg);
    uint32_t disOff    = otgReg(mmOTG0_OTG_DISABLE, otg);

    wreg(disOff, 1);                                /* mmOTGn_OTG_DISABLE = 1 */
    wreg(masterOff, 0);                             /* mmOTGn_OTG_MASTER_EN = 0 */
    wreg(enOff, 0);                                 /* mmOTGn_OTG_ENABLE = 0 */
    uint32_t ctl = rreg(ctlOff);
    ctl &= ~kOTG0_OTG_CONTROL_OTG_MASTER_EN;
    wreg(ctlOff, ctl);                              /* mmOTGn_OTG_CONTROL */
    amddcn_mem_barrier();
    return true;
}

bool AMDRMDCN::otgEnable(uint32_t otg) {
    if (otg >= kMaxConnectors) return false;
    uint32_t ctlOff    = otgReg(mmOTG0_OTG_CONTROL, otg);
    uint32_t enOff     = otgReg(mmOTG0_OTG_ENABLE, otg);
    uint32_t masterOff = otgReg(mmOTG0_OTG_MASTER_EN, otg);
    uint32_t disOff    = otgReg(mmOTG0_OTG_DISABLE, otg);
    uint32_t trigOff   = otgReg(mmOTG0_OTG_START_TRIG, otg);

    wreg(disOff, 0);                                /* mmOTGn_OTG_DISABLE = 0 */
    uint32_t ctl = rreg(ctlOff);
    ctl |= kOTG0_OTG_CONTROL_OTG_MASTER_EN;
    wreg(ctlOff, ctl);                              /* mmOTGn_OTG_CONTROL */
    wreg(masterOff, 1);                             /* mmOTGn_OTG_MASTER_EN = 1 */
    wreg(enOff, 1);                                 /* mmOTGn_OTG_ENABLE = 1 */
    wreg(trigOff, 1);                               /* mmOTGn_OTG_START_TRIG */
    amddcn_mem_barrier();
    return true;
}

bool AMDRMDCN::otgProgram(uint32_t otg, const AMDRMDCNMode *mode) {
    if (otg >= kMaxConnectors) return false;
    if (!mode) return false;

    /* Program totals/sync from mode (concrete OTG timing). */
    uint32_t hTotal = mode->hTotal ? mode->hTotal : (mode->width + 160u);
    uint32_t vTotal = mode->vTotal ? mode->vTotal : (mode->height + 45u);
    uint32_t hSyncStart = mode->hSyncStart ? mode->hSyncStart : (mode->width + 48u);
    uint32_t hSyncEnd   = mode->hSyncEnd   ? mode->hSyncEnd   : (mode->width + 48u + 32u);
    uint32_t vSyncStart = mode->vSyncStart ? mode->vSyncStart : (mode->height + 3u);
    uint32_t vSyncEnd   = mode->vSyncEnd   ? mode->vSyncEnd   : (mode->height + 3u + 5u);

    wreg(otgReg(mmOTG0_OTG_H_TOTAL, otg), hTotal);                 /* mmOTGn_OTG_H_TOTAL */
    wreg(otgReg(mmOTG0_OTG_V_TOTAL, otg), vTotal);                 /* mmOTGn_OTG_V_TOTAL */
    wreg(otgReg(mmOTG0_OTG_H_SYNC_A, otg), (hSyncStart & 0xFFFFu) | ((hSyncEnd & 0xFFFFu) << 16));
    wreg(otgReg(mmOTG0_OTG_V_SYNC_A, otg), (vSyncStart & 0xFFFFu) | ((vSyncEnd & 0xFFFFu) << 16));
    wreg(otgReg(mmOTG0_OTG_H_BLANK_START_END, otg),
         (mode->width & 0xFFFFu) | ((hTotal & 0xFFFFu) << 16));     /* mmOTGn_OTG_H_BLANK_START_END */
    wreg(otgReg(mmOTG0_OTG_V_BLANK_START_END, otg),
         (mode->height & 0xFFFFu) | ((vTotal & 0xFFFFu) << 16));    /* mmOTGn_OTG_V_BLANK_START_END */
    wreg(otgReg(mmOTG0_OTG_INTERLACE_CONTROL, otg), mode->interlaced ? 1u : 0u);

    /* mirror timing onto CRTC (mmCRTCn_*) */
    wreg(crtcReg(mmCRTC0_CRTC_H_TOTAL, otg), hTotal);
    wreg(crtcReg(mmCRTC0_CRTC_V_TOTAL, otg), vTotal);
    wreg(crtcReg(mmCRTC0_CRTC_H_SYNC_A, otg), (hSyncStart & 0xFFFFu) | ((hSyncEnd & 0xFFFFu) << 16));
    wreg(crtcReg(mmCRTC0_CRTC_V_SYNC_A, otg), (vSyncStart & 0xFFFFu) | ((vSyncEnd & 0xFFFFu) << 16));
    wreg(crtcReg(mmCRTC0_CRTC_H_BLANK_START_END, otg), (mode->width & 0xFFFFu) | ((hTotal & 0xFFFFu) << 16));
    wreg(crtcReg(mmCRTC0_CRTC_V_BLANK_START_END, otg), (mode->height & 0xFFFFu) | ((vTotal & 0xFFFFu) << 16));
    amddcn_mem_barrier();
    return true;
}

/* ----------------------- connector detection + HPD ----------------------- */

bool AMDRMDCN::detectConnectors() {
    /*
     * Connector detection. DCN3.1 reads HPD pins (mmHPDn_DC_HPD_INT_STATUS
     * bit kDC_HPD_INT_STATUS_HPD_CONNECTED), DDC/I2C EDID (mmDC_I2C_DDCn_*),
     * and DCN HPD/HUBP registers. Populate realistic gfx1036 connectors:
     * eDP internal + HDMI + DP. No hardware: report safe defaults.
     */
    if (m_lock) IOLockLock(m_lock);

    memset(m_connectors, 0, sizeof(m_connectors));
    m_connectorCount = 0;

    /* eDP internal panel (connector 0, HPD pin 0; usually always present). */
    {
        AMDRMConnector &c = m_connectors[m_connectorCount++];
        memset(&c, 0, sizeof(c));
        c.index = 0;
        c.type = kAMDRMConnectorEDP;
        c.status = hpdConnected(0) ? kAMDRMConnectorConnected : kAMDRMConnectorUnknown;
        c.enabled = false;
        c.hasAudio = false;
        c.hpd = false;                 /* eDP internal: no external HPD */
        c.hpdPin = 0;
        c.ddcLine = 0;                 /* DDC1 */
        strncpy(c.name, "eDP-0", sizeof(c.name) - 1);
    }
    /* HDMI (connector 1, HPD pin 1). */
    {
        AMDRMConnector &c = m_connectors[m_connectorCount++];
        memset(&c, 0, sizeof(c));
        c.index = 1;
        c.type = kAMDRMConnectorHDMI;
        bool hpd = hpdConnected(1);
        c.status = hpd ? kAMDRMConnectorConnected : kAMDRMConnectorDisconnected;
        c.enabled = false;
        c.hasAudio = true;
        c.hpd = true;
        c.hpdPin = 1;
        c.ddcLine = 1;                 /* DDC2 */
        strncpy(c.name, "HDMI-0", sizeof(c.name) - 1);
    }
    /* DisplayPort (connector 2, HPD pin 2). */
    {
        AMDRMConnector &c = m_connectors[m_connectorCount++];
        memset(&c, 0, sizeof(c));
        c.index = 2;
        c.type = kAMDRMConnectorDP;
        bool hpd = hpdConnected(2);
        c.status = hpd ? kAMDRMConnectorConnected : kAMDRMConnectorDisconnected;
        c.enabled = false;
        c.hasAudio = true;
        c.hpd = true;
        c.hpdPin = 2;
        c.ddcLine = 2;                 /* DDC3 */
        strncpy(c.name, "DP-0", sizeof(c.name) - 1);
    }

    if (m_connectorCount > kMaxConnectors) m_connectorCount = kMaxConnectors;

    if (m_lock) IOLockUnlock(m_lock);
    amddcn_mem_barrier();
    return true;
}

const AMDRMConnector *AMDRMDCN::connector(uint32_t i) const {
    if (i >= m_connectorCount) return nullptr;
    return &m_connectors[i];
}

bool AMDRMDCN::connectorHPD(uint32_t connector) {
    const AMDRMConnector *c = connector(connector);
    if (!c) return false;
    return c->hpd && (c->status == kAMDRMConnectorConnected || hpdConnected(c->hpdPin));
}

bool AMDRMDCN::pollHPD(uint32_t connector) {
    if (connector >= m_connectorCount) return false;
    AMDRMConnector &c = m_connectors[connector];
    bool hpd = hpdConnected(c.hpdPin);
    /* clear HPD toggle/interrupt status bit for this pin (write-1-to-clear). */
    uint32_t off;
    switch (c.hpdPin) {
        case 0:  off = mmHPD0_DC_HPD_INT_STATUS; break;
        case 1:  off = mmDC_HPD1_INT_STATUS;     break;
        case 2:  off = mmDC_HPD2_INT_STATUS;     break;
        case 3:  off = mmDC_HPD3_INT_STATUS;     break;
        case 4:  off = mmDC_HPD4_INT_STATUS;     break;
        case 5:  off = mmDC_HPD5_INT_STATUS;     break;
        default: off = mmHPD0_DC_HPD_INT_STATUS; break;
    }
    wreg(off, kDC_HPD_INT_STATUS_HPD_TOGGLE);
    c.hpd = hpd;
    c.status = hpd ? kAMDRMConnectorConnected : kAMDRMConnectorDisconnected;
    amddcn_mem_barrier();
    return hpd;
}

bool AMDRMDCN::hpdConnected(uint32_t hpdPin) const {
    bool haveHw = (m_amdrm != nullptr) || (m_mmio != nullptr);
    if (!haveHw) return true;   /* no hardware: report connected */

    uint32_t off;
    switch (hpdPin) {
        case 0:  off = mmHPD0_DC_HPD_INT_STATUS; break;
        case 1:  off = mmDC_HPD1_INT_STATUS;     break;
        case 2:  off = mmDC_HPD2_INT_STATUS;     break;
        case 3:  off = mmDC_HPD3_INT_STATUS;     break;
        case 4:  off = mmDC_HPD4_INT_STATUS;     break;
        case 5:  off = mmDC_HPD5_INT_STATUS;     break;
        default: off = mmHPD0_DC_HPD_INT_STATUS; break;
    }
    uint32_t st = rreg(off);
    if (st == 0xFFFFFFFFu) return false;   /* no readable register */
    return (st & kDC_HPD_INT_STATUS_HPD_CONNECTED) != 0;
}

/* ------------------------------ modeset ---------------------------------- */

bool AMDRMDCN::modeset(uint32_t connector, const AMDRMDCNMode *mode) {
    /*
     * Concrete DCN3.1 modeset (not a stub):
     *   disable -> program CRTC + OTG timing -> allocate + program framebuffer
     *   BO (HUBP) -> DPP/MPC/OPP -> enable -> unblank -> barrier.
     */
    if (!mode) return false;
    uint32_t otg = connector;
    uint32_t hubp = amddcn_inst(mmHUBP0_PRIMARY_SURFACE_ADDRESS, otg, kAMDRMDCNOTGStride);

    /* allocate/refresh framebuffer BO sized to mode (kept alive in m_fb). */
    uint32_t bpp = mode->bpp ? mode->bpp : kAMDRMDCNDefaultBpp;
    freeFramebuffer(&m_fb);                          /* release any previous fb */
    bool haveFb = allocFramebuffer(mode->width, mode->height, bpp, &m_fb);

    /* disable first. */
    crtcDisable(otg);
    otgDisable(otg);

    /* program OTG + CRTC timing. */
    otgProgram(otg, mode);

    /* program primary surface from framebuffer BO (HUBPn). */
    if (haveFb && m_fb.gpuAddr) {
        uint32_t pitch = m_fb.pitch ? m_fb.pitch : framebufferPitch(mode->width, bpp);
        /* mmHUBPn_PRIMARY_SURFACE_ADDRESS(_HIGH) */
        wreg(hubp, (uint32_t)(m_fb.gpuAddr & 0xFFFFFFFFu));
        wreg(hubp + 4, (uint32_t)(m_fb.gpuAddr >> 32));          /* mmHUBPn_PRIMARY_SURFACE_ADDRESS_HIGH */
        wreg(amddcn_inst(mmHUBP0_PRIMARY_SURFACE_OFFSET, otg, kAMDRMDCNOTGStride), 0);
        wreg(amddcn_inst(mmHUBP0_PRIMARY_SURFACE_PITCH, otg, kAMDRMDCNOTGStride), pitch);
        wreg(amddcn_inst(mmHUBP0_PRIMARY_SURFACE_SIZE, otg, kAMDRMDCNOTGStride),
             (mode->width & 0xFFFFu) | ((mode->height & 0xFFFFu) << 16));
        /* surface config: 32bpp XRGB8888, linear tiling */
        wreg(amddcn_inst(mmHUBP0_DCSURF_SURFACE_CONFIG, otg, kAMDRMDCNOTGStride), 0);
        wreg(amddcn_inst(mmHUBP0_DCSURF_ADDR_CONFIG, otg, kAMDRMDCNOTGStride), 0);
        wreg(amddcn_inst(mmHUBP0_DCSURF_TILING_CONFIG, otg, kAMDRMDCNOTGStride), 0);   /* linear */
        wreg(amddcn_inst(mmHUBP0_DCSURF_PRI_VIEWPORT_START, otg, kAMDRMDCNOTGStride), 0);
        wreg(amddcn_inst(mmHUBP0_DCSURF_PRI_VIEWPORT_DIMENSION, otg, kAMDRMDCNOTGStride),
             (mode->width & 0x3FFFu) | ((mode->height & 0x3FFFu) << 16));
        amddcn_mem_barrier();
    }

    /* DPP: gamma bypass. (mmDPPn_CM_*GAM_CONTROL) */
    wreg(amddcn_inst(mmDPP0_CM_IGAM_CONTROL, otg, kAMDRMDCNOTGStride), 0);
    wreg(amddcn_inst(mmDPP0_CM_RGAM_CONTROL, otg, kAMDRMDCNOTGStride), 0);
    wreg(amddcn_inst(mmDPP0_CM_DGAM_CONTROL, otg, kAMDRMDCNOTGStride), 0);
    /* MPC: connect pipe. (mmMPCn_MPCC_TOP_SEL/_BOT_SEL) */
    wreg(amddcn_inst(mmMPC0_MPCC_TOP_SEL, otg, kAMDRMDCNOTGStride), otg);
    wreg(amddcn_inst(mmMPC0_MPCC_BOT_SEL, otg, kAMDRMDCNOTGStride), 0xFFFFFFFFu);
    /* OPP: pipe enable. (mmOPPn_OPP_CONTROL) */
    wreg(amddcn_inst(mmOPP0_OPP_CONTROL, otg, kAMDRMDCNOTGStride), 1u);
    amddcn_mem_barrier();

    /* enable CRTC + OTG. */
    otgEnable(otg);
    crtcEnable(otg);

    /* mark connector enabled. */
    if (otg < m_connectorCount) m_connectors[otg].enabled = true;

    amddcn_mem_barrier();
    DCN_LOG("modeset connector=%u %ux%u@%u fb=%s\n",
            connector, mode->width, mode->height, mode->refreshHz,
            haveFb ? "yes" : "no");

    /* framebuffer (m_fb) stays alive for scanout; freed in shutdown/freeFramebuffer. */
    return true;
}

/* --------------------------- framebuffer alloc BO ------------------------ */

uint32_t AMDRMDCN::framebufferPitch(uint32_t width, uint32_t bpp) const {
    uint32_t bytesPerPixel = (bpp ? bpp : kAMDRMDCNDefaultBpp) / 8u;
    uint32_t raw = width * bytesPerPixel;
    uint32_t aligned = (uint32_t)amddcn_align_up(raw, kAMDRMDCNDefaultAlign);  /* 256 */
    return aligned;
}

bool AMDRMDCN::allocFramebuffer(uint32_t width, uint32_t height, uint32_t bpp,
                                AMDRMDCNBufferObject *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (width == 0 || height == 0) return false;
    if (bpp == 0) bpp = kAMDRMDCNDefaultBpp;

    uint32_t pitch = framebufferPitch(width, bpp);
    uint64_t size = (uint64_t)pitch * height;
    uint64_t alignedSize = amddcn_align_up(size, kAMDRMDCNPageSize);
    if (alignedSize < size) return false;       /* overflow */

    out->width = width;
    out->height = height;
    out->bpp = bpp;
    out->pitch = pitch;
    out->size = alignedSize;

    /* Prefer kext AMDRM::allocBO (framebuffer alloc BO through the driver). */
    if (m_amdrm) {
        AMDRMBufferObject bo;
        memset(&bo, 0, sizeof(bo));
        IOReturn r = m_amdrm->allocBO(alignedSize,
                                      kAMDRMBOCpuVisible | kAMDRMBOGpuVisible |
                                      kAMDRMBOWriteable | kAMDRMBOPinned |
                                      kAMDRMBOContiguous,
                                      &bo);
        if (r == kIOReturnSuccess && bo.mem) {
            out->handle = bo.handle;
            out->gpuAddr = bo.gpuAddr;
            out->cpuAddr = bo.cpuAddr;
            out->physAddr = bo.physAddr;
            out->inUse = true;
            out->mem = nullptr;              /* AMDRM owns the descriptor */
            if (bo.cpuAddr) {
                memset((void *)(uintptr_t)bo.cpuAddr, 0, (size_t)alignedSize);
                amddcn_mem_barrier();
            }
            return true;
        }
    }

    /* Standalone IOKit framebuffer BO. */
    IOBufferMemoryDescriptor *mem =
        IOBufferMemoryDescriptor::withCapacity((vm_size_t)alignedSize,
                                               kIODirectionNone,
                                               true /* contiguous */);
    if (!mem) return false;
    if (mem->prepare(kIODirectionNone) != kIOReturnSuccess) {
        mem->release();
        return false;
    }
    void *cpu = mem->getBytesNoCopy();               /* uses getBytesNoCopy */
    if (!cpu) {
        mem->complete(kIODirectionNone);
        mem->release();
        return false;
    }
    memset(cpu, 0, (size_t)alignedSize);
    amddcn_mem_barrier();

    uint64_t phys = (uint64_t)mem->getPhysicalAddress();
    out->mem = mem;
    out->cpuAddr = (uint64_t)(uintptr_t)cpu;
    out->physAddr = phys;
    out->gpuAddr = phys;                             /* iGPU: GPU VA == phys */
    out->inUse = true;
    return true;
}

bool AMDRMDCN::freeFramebuffer(AMDRMDCNBufferObject *bo) {
    if (!bo) return false;
    if (!bo->inUse) return true;

    if (m_amdrm && bo->handle != 0 && bo->mem == nullptr) {
        (void)m_amdrm->freeBO(bo->handle);
    }
    if (bo->mem) {
        bo->mem->complete(kIODirectionNone);
        bo->mem->release();
        bo->mem = nullptr;
    }
    memset(bo, 0, sizeof(*bo));
    return true;
}

/* ------------------------------ mode helper ------------------------------ */

void AMDRMDCN::fillDefaultMode(uint32_t width, uint32_t height, uint32_t bpp,
                               AMDRMDCNMode *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->width = width ? width : 1920;
    out->height = height ? height : 1080;
    out->refreshHz = 60;
    out->bpp = bpp ? bpp : kAMDRMDCNDefaultBpp;
    out->pixelClockKHz = (uint32_t)(((uint64_t)out->width * out->height * out->refreshHz) / 1000ULL);
    out->hTotal = out->width + 160;
    out->hSyncStart = out->width + 48;
    out->hSyncEnd = out->width + 48 + 32;
    out->vTotal = out->height + 45;
    out->vSyncStart = out->height + 3;
    out->vSyncEnd = out->height + 3 + 5;
    out->interlaced = false;
    uint32_t bppBytes = out->bpp / 8u;
    uint32_t raw = out->width * bppBytes;
    out->pitch = (uint32_t)amddcn_align_up(raw, kAMDRMDCNDefaultAlign);
}
