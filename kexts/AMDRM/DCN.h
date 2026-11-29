/* DCN.h
 *
 * AMD DCN 3.1 (Display Core Next) bring-up for HeavenlyRadeon AMDRM kext.
 *
 * Target: AMD Radeon 610M, gfx1036 (RDNA2 iGPU, PCI 1002:1681, DCN 3.1).
 *
 * Implements DCN3.1 init, CRTC disable/enable, OTG control, connector
 * detection, HPD (hot-plug detect), modeset stub, and framebuffer
 * buffer-object allocation (BO). Register names are realistic gfx1036 DCN3.1
 * names mirroring Linux amdgpu `dcn_3_1_*`; numeric offsets share conventions
 * and are marked as needing silicon verification. Stub-safe: no MMIO when no
 * base is mapped, bounded waits, no asserts.
 *
 * Reuses AMDRM.h connector + BO types. Safe kext C++: no `super-call`, no
 * IOLock-Create (IOLockAlloc), no extra barrier API (__sync_synchronize), no
 * exceptions, no RTTI. Buildable.
 */
#ifndef AMDRM_DCN_H
#define AMDRM_DCN_H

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

/* Reuse connector + BO types from AMDRM. */
#include "AMDRM.h"

#ifndef NULL
#define NULL nullptr
#endif

/* ======================================================================= */
/* DCN 3.1 version / IP                                                    */
/* ======================================================================= */

#define kAMDRMDCNIPMajor        3
#define kAMDRMDCNIPMinor        1
#define kAMDRMDCNIPRevision     0
#define kAMDRMDCNIPVersion      0x0301u   /* DCN 3.1 */

/* ======================================================================= */
/* DCN 3.1 register names (realistic gfx1036; guarded; stub-safe offsets).  */
/*                                                                         */
/* Linux amdgpu style `mmCRTCn_*`, `mmOTGn_*`, `mmHPDn_*`, `mmHUBPn_*`,     */
/* `mmDPPn_*`, `mmMPCn_*`, `mmOPPn_*`. Offsets are illustrative; verify on  */
/* silicon. They are named symbols, never asserted.                         */
/* ======================================================================= */

/* --- CRTC (timing controller) --- */
#define mmCRTC0_CRTC_CONTROL                    0x5000u
#define mmCRTC0_CRTC_MASTER_EN                  0x5004u
#define mmCRTC0_CRTC_ENABLE                     0x5008u
#define mmCRTC0_CRTC_BLANK_CONTROL              0x500Cu
#define mmCRTC0_CRTC_BLANK_DATA_COLOR           0x5010u
#define mmCRTC0_CRTC_DISP_READ_REQUEST_DISABLE  0x5014u
#define mmCRTC0_CRTC_H_TOTAL                    0x5018u
#define mmCRTC0_CRTC_H_BLANK_START_END          0x501Cu
#define mmCRTC0_CRTC_H_SYNC_A                   0x5020u
#define mmCRTC0_CRTC_H_SYNC_B                   0x5024u
#define mmCRTC0_CRTC_V_TOTAL                    0x5028u
#define mmCRTC0_CRTC_V_BLANK_START_END          0x502Cu
#define mmCRTC0_CRTC_V_SYNC_A                   0x5030u
#define mmCRTC0_CRTC_V_SYNC_B                   0x5034u
#define mmCRTC0_CRTC_START_LINE                 0x5038u
#define mmCRTC0_CRTC_STEREO_CONTROL             0x503Cu
#define mmCRTC0_CRTC_3D_STRUCTURE_CONTROL       0x5040u
#define mmCRTC0_CRTC_COUNT_CONTROL              0x5044u
#define mmCRTC0_CRTC_STATUS                     0x5048u
#define mmCRTC0_CRTC_STATUS_POSITION            0x504Cu
#define mmCRTC0_CRTC_NOM_VERT_POSITION          0x5050u
#define mmCRTC0_CRTC_VERT_SYNC_CONTROL          0x5054u
#define mmCRTC0_CRTC_TRIGB_CNTL                 0x5058u
#define mmCRTC0_CRTC_FORCE_COUNT_NOW_CNTL       0x505Cu
#define mmCRTC0_CRTC_DOUBLE_BUFFER_CONTROL      0x5060u

/* CRTC_CONTROL bits (realistic DCN3.1). */
#define kCRTC0_CRTC_CONTROL_CRTC_MASTER_EN        (1u << 0)
#define kCRTC0_CRTC_CONTROL_CRTC_DISP_READ_REQ    (1u << 8)
#define kCRTC0_CRTC_CONTROL_CRTC_FIELD_NUMBER     (1u << 16)

/* --- OTG (output timing generator) --- */
#define mmOTG0_OTG_CONTROL                      0x5100u
#define mmOTG0_OTG_MASTER_EN                    0x5104u
#define mmOTG0_OTG_ENABLE                       0x5108u
#define mmOTG0_OTG_DISABLE                      0x510Cu
#define mmOTG0_OTG_BLANK_CONTROL                0x5110u
#define mmOTG0_OTG_INTERLACE_CONTROL            0x5114u
#define mmOTG0_OTG_START_TRIG                   0x5118u
#define mmOTG0_OTG_FORCE_COUNT_NOW              0x511Cu
#define mmOTG0_OTG_GLOBAL_SYNC                  0x5120u
#define mmOTG0_OTG_V_SYNC_MODE                  0x5124u
#define mmOTG0_OTG_DOUBLE_BUFFER_CONTROL        0x5128u
#define mmOTG0_OTG_H_TOTAL                      0x5130u
#define mmOTG0_OTG_H_BLANK_START_END            0x5134u
#define mmOTG0_OTG_H_SYNC_A                     0x5138u
#define mmOTG0_OTG_V_TOTAL                      0x5140u
#define mmOTG0_OTG_V_BLANK_START_END            0x5144u
#define mmOTG0_OTG_V_SYNC_A                     0x5148u
#define mmOTG0_OTG_VERT_SYNC_CONTROL            0x514Cu
#define mmOTG0_OTG_PIXEL_FORMAT                 0x5150u
#define mmOTG0_OTG_CRC_CNTL                     0x5154u
#define mmOTG0_OTG_TEST_PATTERN_PARAMETERS      0x5158u
#define mmOTG0_OTG_TEST_PATTERN_CONTROL         0x515Cu
#define mmOTG0_OTG_COUNT_CONTROL                0x5160u

/* OTG_CONTROL bits. */
#define kOTG0_OTG_CONTROL_OTG_MASTER_EN         (1u << 0)
#define kOTG0_OTG_CONTROL_OTG_DISABLE           (1u << 8)

/* --- HUBP (hub pipe) --- */
#define mmHUBP0_HUBP_CLK_CNTL                   0x5200u
#define mmHUBP0_DCHUBP_CNTL                     0x5204u
#define mmHUBP0_PRIMARY_SURFACE_ADDRESS         0x5208u
#define mmHUBP0_PRIMARY_SURFACE_ADDRESS_HIGH    0x520Cu
#define mmHUBP0_PRIMARY_SURFACE_OFFSET          0x5210u
#define mmHUBP0_PRIMARY_SURFACE_PITCH           0x5214u
#define mmHUBP0_PRIMARY_SURFACE_SIZE            0x5218u
#define mmHUBP0_DCSURF_SURFACE_CONFIG           0x521Cu
#define mmHUBP0_DCSURF_ADDR_CONFIG              0x5220u
#define mmHUBP0_DCSURF_TILING_CONFIG            0x5224u
#define mmHUBP0_DCSURF_PRI_VIEWPORT_START       0x5228u
#define mmHUBP0_DCSURF_PRI_VIEWPORT_DIMENSION   0x522Cu

/* --- DPP (display pipe + processor) --- */
#define mmDPP_TOP0_DPP_CONTROL                  0x5300u
#define mmDPP0_DPP_CONTROL                      0x5300u
#define mmDPP0_DPP_CRC_CNTL                     0x5304u
#define mmDPP0_CM_IGAM_CONTROL                  0x5308u
#define mmDPP0_CM_RGAM_CONTROL                  0x530Cu
#define mmDPP0_CM_DGAM_CONTROL                  0x5310u
#define mmDPP0_CURSOR_CONTROL                   0x5314u
#define mmDPP0_CURSOR_POSITION                  0x5318u
#define mmDPP0_CURSOR_HOT_SPOT                  0x531Cu
#define mmDPP0_CURSOR_SURFACE_ADDRESS           0x5320u

/* --- MPC (multi-pipe combiner) --- */
#define mmMPCC0_MPCC_CONTROL                    0x5400u
#define mmMPC0_MPCC_CONTROL                     0x5400u
#define mmMPCC0_MPCC_STATUS                     0x5404u
#define mmMPC0_MPCC_STATUS                      0x5404u
#define mmMPC0_MPCC_TOP_SEL                     0x5408u
#define mmMPC0_MPCC_BOT_SEL                     0x540Cu
#define mmMPC0_MPCC_UPDATE                      0x5410u

/* --- OPP (output pixel processor) --- */
#define mmOPP_PIPE0_OPP_CONTROL                 0x5500u
#define mmOPP0_OPP_CONTROL                      0x5500u
#define mmOPP0_OPP_PIPE_CONTROL                 0x5504u
#define mmOPP0_OPP_CRC_CONTROL                  0x5508u
#define mmOPP0_OPP_PIPE_CRC_CONTROL             0x5508u

/* --- DPG / ODM --- */
#define mmDPG0_DPG_CONTROL                      0x5600u
#define mmODM0_OPTC_INPUT_GLOBAL_CONTROL        0x5610u

/* --- HPD (hot plug detect) --- */
#define mmHPD0_DC_HPD_INT_STATUS                0x5700u
#define mmHPD0_DC_HPD_INT_CONTROL               0x5704u
#define mmHPD0_DC_HPD_TOGGLE_FILT_CNTL          0x5708u
#define mmHPD0_DC_HPD_CONTROL                   0x570Cu
#define mmHPD0_DC_HPD_REFCLK_CNTL               0x5710u
#define mmDC_HPD1_INT_STATUS                    0x5714u
#define mmDC_HPD1_INT_CONTROL                   0x5718u
#define mmDC_HPD1_TOGGLE_FILT_CNTL              0x571Cu
#define mmDC_HPD2_INT_STATUS                    0x5720u
#define mmDC_HPD3_INT_STATUS                    0x5724u
#define mmDC_HPD4_INT_STATUS                    0x5728u
#define mmDC_HPD5_INT_STATUS                    0x572Cu

/* HPD status bits. */
#define kDC_HPD_INT_STATUS_HPD_PIN             (1u << 0)   /* pin level        */
#define kDC_HPD_INT_STATUS_HPD_TOGGLE          (1u << 1)   /* toggled          */
#define kDC_HPD_INT_STATUS_HPD_SENSE           (1u << 2)   /* sense            */
#define kDC_HPD_INT_STATUS_HPD_CONNECTED       (1u << 0)

/* --- DDC / I2C (connector detection) --- */
#define mmDC_I2C_DDC1_SETUP                     0x5800u
#define mmDC_I2C_DDC1_SPEED                     0x5804u
#define mmDC_I2C_DDC1_HW_STATUS                 0x5808u
#define mmDC_I2C_ARBITRATION                    0x580Cu

/* --- DCN misc / DCCG / DIO / DMU --- */
#define mmDCN_DCCG_DCCG_CONTROL                 0x5900u
#define mmDCCG_DCCG_CONTROL                     0x5900u
#define mmDIO_DIO_CLOCK_CNTL                    0x5910u
#define mmDMU_MEM_PWR_CNTL                      0x5920u
#define mmDMU_CLK_CNTL                          0x5930u

/* framebuffer / surface */
#define kAMDRMDCNPageSize                       4096u
#define kAMDRMDCNDefaultBpp                     32u
#define kAMDRMDCNDefaultAlign                   256u

/* ======================================================================= */
/* DCN framebuffer buffer object (BO).                                      */
/* ======================================================================= */

struct AMDRMDCNBufferObject {
    uint64_t handle;                /* kext BO handle (AMDRM::allocBO)      */
    uint64_t size;                  /* byte size (page aligned)             */
    uint64_t gpuAddr;               /* GPU VA                               */
    uint64_t cpuAddr;               /* kernel VA                            */
    uint64_t physAddr;              /* physical address                     */
    uint32_t pitch;                 /* bytes per scanline                   */
    uint32_t width;
    uint32_t height;
    uint32_t bpp;                   /* bits per pixel                       */
    uint32_t format;                /* surface format                       */
    bool     inUse;

    /* Standalone IOKit backing when not using AMDRM::allocBO. */
    IOBufferMemoryDescriptor *mem;
};

/* ======================================================================= */
/* DCN mode (modeset stub).                                                 */
/* ======================================================================= */

struct AMDRMDCNMode {
    uint32_t width;
    uint32_t height;
    uint32_t refreshHz;             /* vertical refresh                     */
    uint32_t bpp;                   /* bits per pixel                       */
    uint32_t pixelClockKHz;         /* pixel clock                          */
    uint32_t hTotal, hSyncStart, hSyncEnd, hSyncPolarity;
    uint32_t vTotal, vSyncStart, vSyncEnd, vSyncPolarity;
    uint32_t pitch;                 /* fb pitch bytes                       */
    bool     interlaced;
    bool     reserved[3];
};

/* ======================================================================= */
/* DCN3.1 class.                                                            */
/* ======================================================================= */

class AMDRMDCN {
public:
    AMDRMDCN();
    ~AMDRMDCN();

    /* ---- lifecycle ---- */
    bool init(AMDRM *amdrm = nullptr,
              volatile uint8_t *mmio = nullptr,
              uint64_t mmioSize = 0);
    bool dcnInit();                 /* DCN3.1 init                          */
    void shutdown();
    void dcnShutdown();
    bool dcnIsReady() const { return m_ready; }

    /* ---- register access (stub-safe) ---- */
    uint32_t rreg(uint32_t offset) const;
    void     wreg(uint32_t offset, uint32_t value);

    /* per-CRTC offset helper: CRTCn_* registers are `base + n*stride`. */
    static uint32_t crtcReg(uint32_t regBase, uint32_t crtc) { return regBase + crtc * kAMDRMDCNCRTCStride; }
    static uint32_t otgReg(uint32_t regBase, uint32_t otg)   { return regBase + otg * kAMDRMDCNOTGStride; }

    /* ---- CRTC disable/enable ---- */
    bool crtcDisable(uint32_t crtc);          /* CRTC disable               */
    bool crtcEnable(uint32_t crtc);           /* CRTC enable                */
    bool crtcIsEnabled(uint32_t crtc) const;

    /* ---- OTG ---- */
    bool otgDisable(uint32_t otg);            /* OTG disable                */
    bool otgEnable(uint32_t otg);             /* OTG enable                 */
    bool otgProgram(uint32_t otg, const AMDRMDCNMode *mode);

    /* ---- connector detection + HPD ---- */
    bool detectConnectors();                  /* connector detection        */
    bool dcnDetectConnectors() { return detectConnectors(); }
    uint32_t connectorCount() const { return m_connectorCount; }
    const AMDRMConnector *connector(uint32_t i) const;
    bool connectorHPD(uint32_t connector);    /* HPD query                  */
    bool pollHPD(uint32_t connector);         /* re-read HPD pin            */
    bool hpdConnected(uint32_t hpdPin) const; /* read HPD status register   */

    /* ---- modeset stub ---- */
    bool modeset(uint32_t connector, const AMDRMDCNMode *mode); /* modeset stub */
    bool dcnModeset(uint32_t connector, const AMDRMDCNMode *mode) { return modeset(connector, mode); }

    /* ---- framebuffer alloc BO ---- */
    bool allocFramebuffer(uint32_t width, uint32_t height, uint32_t bpp,
                          AMDRMDCNBufferObject *out);   /* framebuffer alloc BO */
    bool freeFramebuffer(AMDRMDCNBufferObject *bo);
    uint32_t framebufferPitch(uint32_t width, uint32_t bpp) const;

    /* default mode helper. */
    static void fillDefaultMode(uint32_t width, uint32_t height, uint32_t bpp,
                                AMDRMDCNMode *out);

    /* DCN3.1 register-space stride per CRTC/OTG instance (realistic). */
    static const uint32_t kAMDRMDCNCRTCStride = 0x100u;
    static const uint32_t kAMDRMDCNOTGStride  = 0x100u;

private:
    AMDRM            *m_amdrm;
    volatile uint8_t *m_mmio;
    uint64_t          m_mmioSize;

    bool              m_initialized;
    bool              m_ready;

    IOLock           *m_lock;         /* IOLockAlloc                         */

    /* connectors */
    AMDRMConnector    m_connectors[kMaxConnectors];
    uint32_t          m_connectorCount;

    /* framebuffer */
    AMDRMDCNBufferObject m_fb;

    /* per-CRTC enabled shadow */
    bool              m_crtcEnabled[kMaxConnectors];

    uint32_t          m_dcnIPVersion;
};

#endif /* AMDRM_DCN_H */
