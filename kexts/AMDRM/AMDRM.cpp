/* AMDRM.cpp
 *
 * Comprehensive IOKit kext for Radeon 610M (AMD gfx1036, PCI 1002:1681).
 *
 * Buildable on macOS 15 (Sequoia) with clang++ (C++17 kext).
 *   clang++ -std=c++17 -arch x86_64 -c AMDRM.cpp -o AMDRM.o \
 *       -isysroot $(xcrun --sdk macosx --show-sdk-path) \
 *       -I$(xcrun --sdk macosx --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers \
 *       -I$(xcrun --sdk macosx --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers/IOKit \
 *       -fno-rtti -fno-exceptions -fapple-kext -mkernel ...
 *
 * No 'super::' is used. Explicit base-class calls are used:
 *   IOService::start / IOService::stop / IOService::terminate / ...
 *   IOUserClient::start / IOUserClient::stop / IOUserClient::initWithTask / ...
 *
 * Only safe public IOKit headers are included (see AMDRM.h).
 */

#include "AMDRM.h"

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

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <sys/types.h>

#define kAMDRMLogPrefix "AMDRM"

#define AMDRM_LOG(fmt, ...) IOLog(kAMDRMLogPrefix ": " fmt, ##__VA_ARGS__)

/* --------------------------- small utilities ---------------------------- */

static inline uint64_t amdrm_align_up(uint64_t value, uint64_t alignment) {
    if (alignment == 0) return value;
    return (value + (alignment - 1ULL)) & ~(alignment - 1ULL);
}

static inline uint32_t amdrm_log2u(uint32_t v) {
    uint32_t r = 0;
    if (v == 0) return 0;
    v--;
    while (v) { v >>= 1; r++; }
    return r;
}

static inline uint32_t amdrm_min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static inline uint64_t amdrm_min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

/* ============================ AMDRMFence ================================= */

AMDRMFence::AMDRMFence()
    : m_lock(nullptr), m_event(nullptr), m_signaled(false),
      m_completed(0), m_addr(0), m_value(1), m_waiters(0), m_mem(nullptr) {
}

AMDRMFence::~AMDRMFence() {
    destroy();
}

bool AMDRMFence::init(uint64_t addr, uint64_t value) {
    if (m_lock) return true;
    m_lock = IOLockAlloc();
    if (!m_lock) return false;
    m_event = (void *)this;
    m_addr = addr;
    m_value = value ? value : 1;
    m_signaled = false;
    m_completed = 0;
    m_waiters = 0;
    m_mem = addr ? (volatile uint32_t *)(uintptr_t)addr : nullptr;
    return true;
}

void AMDRMFence::destroy() {
    if (m_lock) {
        IOLockLock(m_lock);
        m_signaled = true;
        IOLockWakeup(m_lock, m_event, true);
        IOLockUnlock(m_lock);
        IOLockFree(m_lock);
        m_lock = nullptr;
    }
    m_mem = nullptr;
}

void AMDRMFence::signal(uint64_t completedValue) {
    if (!m_lock) { m_signaled = true; m_completed = completedValue; return; }
    IOLockLock(m_lock);
    m_completed = completedValue;
    m_signaled = true;
    IOLockWakeup(m_lock, m_event, true);
    IOLockUnlock(m_lock);
}

void AMDRMFence::signal() { signal(m_value); }

bool AMDRMFence::wait(uint64_t timeoutMs) {
    if (!m_lock) return m_signaled;
    IOLockLock(m_lock);
    if (timeoutMs == 0) {
        while (!m_signaled) {
            m_waiters++;
            IOLockSleep(m_lock, m_event, THREAD_UNINT);
            m_waiters--;
        }
    } else {
        uint64_t waited = 0;
        while (!m_signaled && waited < timeoutMs) {
            IOLockUnlock(m_lock);
            IOSleep(1);                 /* 1 ms */
            waited++;
            IOLockLock(m_lock);
        }
    }
    bool ok = m_signaled;
    IOLockUnlock(m_lock);
    return ok;
}

bool AMDRMFence::waitMemory(uint64_t timeoutMs) {
    uint64_t waited = 0;
    while (waited <= timeoutMs) {
        if (checkMemory()) return true;
        IOSleep(1);
        waited++;
        if (timeoutMs == 0 && waited > timeoutMs) { /* indefinite */ }
        if (timeoutMs != 0 && waited >= timeoutMs) break;
    }
    return checkMemory();
}

bool AMDRMFence::isSignaled() const { return m_signaled; }
uint64_t AMDRMFence::completedValue() const { return m_completed; }
uint64_t AMDRMFence::address() const { return m_addr; }
uint64_t AMDRMFence::value() const { return m_value; }

void AMDRMFence::setAddress(uint64_t addr) {
    m_addr = addr;
    m_mem = addr ? (volatile uint32_t *)(uintptr_t)addr : nullptr;
}

void AMDRMFence::setValue(uint64_t value) { m_value = value ? value : 1; }

bool AMDRMFence::checkMemory() {
    if (!m_mem) return m_signaled;
    uint32_t v = OSSwapLittleToHostInt32(*m_mem);
    if ((uint64_t)v >= m_value) {
        signal((uint64_t)v);
        return true;
    }
    return m_signaled;
}

/* ========================== PM4PacketBuilder ============================= */

PM4PacketBuilder::PM4PacketBuilder()
    : m_buf(nullptr), m_capacity(0), m_count(0), m_inPacket(false) {}

PM4PacketBuilder::~PM4PacketBuilder() {}

bool PM4PacketBuilder::begin(uint8_t opcode, uint16_t count) {
    if (m_inPacket) return false;
    m_inPacket = true;
    m_count = 1;
    (void)opcode;
    (void)count;
    return true;
}

bool PM4PacketBuilder::arg(uint32_t value) {
    if (!m_inPacket) return false;
    m_count++;
    (void)value;
    return true;
}

bool PM4PacketBuilder::arg64(uint64_t value) {
    if (!m_inPacket) return false;
    m_count += 2;
    (void)value;
    return true;
}

bool PM4PacketBuilder::end(uint32_t *out, uint32_t *outCount) const {
    if (!m_inPacket) return false;
    if (outCount) *outCount = m_count;
    if (out) *out = 0;
    return true;
}

uint32_t *PM4PacketBuilder::data() { return m_buf; }
uint32_t  PM4PacketBuilder::count() const { return m_count; }

uint32_t PM4PacketBuilder::buildNOP(uint32_t *buf, uint32_t nopDWORDs) {
    if (!buf) return 0;
    if (nopDWORDs == 0) nopDWORDs = 1;
    buf[0] = pm4Packet3(PKT3_NOP, (uint16_t)(nopDWORDs - 1));
    for (uint32_t i = 1; i < nopDWORDs; i++) buf[i] = 0;
    return nopDWORDs; /* total dwords incl header? header+nopDWORDs-1 = nopDWORDs */;
}

uint32_t PM4PacketBuilder::buildWriteData(uint32_t *buf,
                                          uint64_t dstAddr,
                                          const uint32_t *data,
                                          uint32_t dataDWORDs,
                                          uint32_t dstSel,
                                          bool wrConfirm) {
    if (!buf) return 0;
    uint16_t count = (uint16_t)(3 + dataDWORDs); /* 4 hdr args + data - 1 */
    buf[0] = pm4Packet3(PKT3_WRITE_DATA, count);
    buf[1] = dstSel | (wrConfirm ? kWRITE_DATA_WR_CONFIRM : 0u) | kWRITE_DATA_ENGINE_ME;
    buf[2] = 0u;                                 /* cache policy */
    buf[3] = (uint32_t)(dstAddr & 0xFFFFFFFFu);
    buf[4] = (uint32_t)(dstAddr >> 32);
    for (uint32_t i = 0; i < dataDWORDs; i++) buf[5 + i] = data ? data[i] : 0u;
    return 5 + dataDWORDs;
}

uint32_t PM4PacketBuilder::buildCopyData(uint32_t *buf,
                                         uint64_t srcAddr,
                                         uint64_t dstAddr,
                                         bool srcImmediate,
                                         bool wrConfirm) {
    if (!buf) return 0;
    uint32_t srcSel = srcImmediate ? kCOPY_DATA_SRC_SEL_IMM_DATA : kCOPY_DATA_SRC_SEL_MEMORY;
    uint32_t dstSel = kCOPY_DATA_DST_SEL_MEMORY;
    buf[0] = pm4Packet3(PKT3_COPY_DATA, 4);
    buf[1] = srcSel | (dstSel << 8) | (wrConfirm ? kCOPY_DATA_WR_CONFIRM : 0u) | kCOPY_DATA_ENGINE_ME;
    buf[2] = (uint32_t)(srcAddr & 0xFFFFFFFFu);
    buf[3] = (uint32_t)(srcAddr >> 32);
    buf[4] = (uint32_t)(dstAddr & 0xFFFFFFFFu);
    buf[5] = (uint32_t)(dstAddr >> 32);
    return 6;
}

uint32_t PM4PacketBuilder::buildIndirectBuffer(uint32_t *buf,
                                               uint64_t ibAddr,
                                               uint32_t ibSizeDWORDs,
                                               uint32_t vmid) {
    if (!buf) return 0;
    buf[0] = pm4Packet3(PKT3_INDIRECT_BUFFER, 2);
    buf[1] = (uint32_t)(ibAddr & 0xFFFFFFFFu);                 /* IB_BASE_LO */
    buf[2] = (uint32_t)((ibAddr >> 32) & kIB_BASE_HI_MASK);    /* IB_BASE_HI */
    buf[3] = (ibSizeDWORDs & kIB_SIZE_MASK) | ((vmid & kIB_VMID_MASK) << kIB_VMID_SHIFT);
    return 4;
}

/* ============================== AMDRM ==================================== */

OSDefineMetaClassAndStructors(AMDRM, IOService)

bool AMDRM::init(OSDictionary *properties) {
    if (!IOService::init(properties)) return false;

    m_pci = nullptr;
    m_mmioMap = nullptr;
    m_mmio = nullptr;
    m_mmioSize = 0;
    m_vendorID = 0;
    m_deviceID = 0;
    m_revisionID = 0;
    m_gpuID = 0;
    m_gfxIPMajor = AMD_GFX10_3_IP_MAJOR;
    m_gfxIPMinor = AMD_GFX10_3_IP_MINOR;
    m_gfxIPRevision = AMD_GFX10_3_IP_REVISION;
    m_isIGPU = true;
    m_hasVRAM = false;
    m_vramSize = 0;
    m_gttSize = 0;
    m_gartSize = kGartDefaultSize;

    m_gartMem = nullptr;
    m_gartTable = nullptr;
    m_gartPhys = 0;
    m_gartGPUAddr = 0;
    m_gartVA = kGartDefaultSize;
    m_gartNextVA = kGartDefaultSize;
    m_gartEntries = kGartDefaultSize / kPageSize;
    m_gartReady = false;

    memset(&m_ring, 0, sizeof(m_ring));
    memset(m_bos, 0, sizeof(m_bos));
    m_boCount = 0;
    m_nextBOHandle = 1;
    memset(m_fences, 0, sizeof(m_fences));
    m_fenceCount = 0;
    m_fenceSeqno = 0;
    m_lastFenceAddr = 0;
    m_lastFenceValue = 1;

    m_pspReady = false;
    m_smuReady = false;
    m_dcnReady = false;
    memset(m_connectors, 0, sizeof(m_connectors));
    m_connectorCount = 0;

    m_workLoop = nullptr;
    m_commandGate = nullptr;
    m_interrupt = nullptr;

    m_lock = IOLockAlloc();
    m_ringLock = IOLockAlloc();
    m_fenceLock = IOLockAlloc();
    if (!m_lock || !m_ringLock || !m_fenceLock) return false;

    m_started = false;
    m_terminated = false;
    m_pciOpened = false;
    return true;
}

void AMDRM::free() {
    /* drain BOs */
    for (uint32_t i = 0; i < kMaxBOs; i++) {
        if (m_bos[i].inUse && m_bos[i].mem) {
            m_bos[i].mem->complete(kIODirectionNone);
            m_bos[i].mem->release();
            m_bos[i].mem = nullptr;
        }
    }
    /* drain fences */
    for (uint32_t i = 0; i < kMaxFences; i++) {
        if (m_fences[i]) { m_fences[i]->destroy(); delete m_fences[i]; m_fences[i] = nullptr; }
    }
    if (m_lock) { IOLockFree(m_lock); m_lock = nullptr; }
    if (m_ringLock) { IOLockFree(m_ringLock); m_ringLock = nullptr; }
    if (m_fenceLock) { IOLockFree(m_fenceLock); m_fenceLock = nullptr; }

    IOService::free();
}

/* ------------------------------- PCI ----------------------------------- */

bool AMDRM::initPCI(IOPCIDevice *provider) {
    m_pci = provider;
    if (!m_pci) return false;
    if (!m_pci->open(this)) {
        /* still allow; some platforms don't require open */
    } else {
        m_pciOpened = true;
    }
    m_pci->setMemoryEnable(true);
    m_pci->setIOEnable(true);
    m_pci->setBusMasterEnable(true);
    return true;
}

void AMDRM::teardownPCI() {
    if (m_pci) {
        if (m_pciOpened) { m_pci->close(this); m_pciOpened = false; }
        m_pci = nullptr;
    }
}

bool AMDRM::mapBAR0() {
    if (!m_pci) return false;
    /* BAR0 = PCI config Base Address Register 0 (kIOPCIConfigBaseAddress0). */
    IODeviceMemory *bar0 = m_pci->getDeviceMemoryWithIndex(0);
    if (!bar0) {
        AMDRM_LOG("BAR0 IODeviceMemory missing\n");
        return false;
    }
    m_mmioMap = bar0->map(0);
    if (!m_mmioMap) {
        /* fallback: mapDeviceMemoryWithRegister */
        m_mmioMap = m_pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    }
    if (!m_mmioMap) {
        AMDRM_LOG("BAR0 map failed\n");
        return false;
    }
    m_mmio = (volatile uint8_t *)m_mmioMap->getVirtualAddress();
    m_mmioSize = m_mmioMap->getLength();
    AMDRM_LOG("BAR0 MMIO base=%p size=%llu\n",
              (void *)m_mmio, (unsigned long long)m_mmioSize);
    return m_mmio != nullptr;
}

void AMDRM::unmapBAR0() {
    if (m_mmioMap) { m_mmioMap->release(); m_mmioMap = nullptr; }
    m_mmio = nullptr;
    m_mmioSize = 0;
}

/* ---------------------- register read/write (MMIO) ---------------------- */

uint32_t AMDRM::rreg(uint32_t offset) const {
    if (!m_mmio) return 0xFFFFFFFFu;
    if (m_mmioSize && (uint64_t)offset + 4ULL > m_mmioSize) return 0xFFFFFFFFu;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    uint32_t raw = *addr;
    return OSSwapLittleToHostInt32(raw);
}

void AMDRM::wreg(uint32_t offset, uint32_t value) {
    if (!m_mmio) return;
    if (m_mmioSize && (uint64_t)offset + 4ULL > m_mmioSize) return;
    volatile uint32_t *addr = (volatile uint32_t *)(m_mmio + offset);
    *addr = OSSwapHostToLittleInt32(value);
    __sync_synchronize();
}

uint64_t AMDRM::rreg64(uint32_t offset) const {
    uint64_t lo = (uint64_t)rreg(offset);
    uint64_t hi = (uint64_t)rreg(offset + 4u);
    return lo | (hi << 32);
}

void AMDRM::wreg64(uint32_t offset, uint64_t value) {
    wreg(offset, (uint32_t)(value & 0xFFFFFFFFu));
    wreg(offset + 4u, (uint32_t)(value >> 32));
    __sync_synchronize();
}

/* ---------------------------- GPU identity ------------------------------ */

uint16_t AMDRM::readVendorID() const {
    if (!m_pci) return 0;
    return m_pci->configRead16(kIOPCIConfigVendorID);
}

uint16_t AMDRM::readDeviceID() const {
    if (!m_pci) return 0;
    return m_pci->configRead16(kIOPCIConfigDeviceID);
}

uint8_t AMDRM::readRevisionID() const {
    if (!m_pci) return 0;
    return m_pci->configRead8(kIOPCIConfigRevisionID);
}

bool AMDRM::isAMD() const { return m_vendorID == AMD_VENDOR_ID; }

bool AMDRM::isRadeon610M() const {
    return m_vendorID == AMD_VENDOR_ID && m_deviceID == AMD_DEVICE_ID_610M;
}

uint32_t AMDRM::gpuID() const { return m_deviceID; }

bool AMDRM::identifyGPU() {
    m_vendorID = readVendorID();
    m_deviceID = readDeviceID();
    m_revisionID = readRevisionID();
    m_gpuID = m_deviceID;

    /* gfx1036 RDNA2 iGPU; no dedicated VRAM */
    m_gfxIPMajor = AMD_GFX10_3_IP_MAJOR;
    m_gfxIPMinor = AMD_GFX10_3_IP_MINOR;
    m_gfxIPRevision = AMD_GFX10_3_IP_REVISION;
    m_isIGPU = true;
    m_hasVRAM = false;
    m_vramSize = 0;

    /* Optional hardware ID scratch reads (non-fatal). */
    uint32_t hw0 = rreg(mmGC_HW_ID0);
    uint32_t hw1 = rreg(mmGC_HW_ID1);
    (void)hw0; (void)hw1;

    AMDRM_LOG("GPU vendor=0x%04x device=0x%04x rev=0x%02x gfx1036=%s 1002:1681=%s\n",
              m_vendorID, m_deviceID, m_revisionID,
              isAMD() ? "yes" : "no",
              isRadeon610M() ? "yes" : "no");
    return m_vendorID == AMD_VENDOR_ID;
}

/* --------------------- memory controller + GART ------------------------- */

bool AMDRM::memInit() {
    /* iGPU: no VRAM; GTT lives in system memory; GART maps GPU VA -> phys. */
    m_isIGPU = true;
    m_hasVRAM = false;
    m_vramSize = 0;
    m_gartSize = kGartDefaultSize;
    /* GTT size: use a sensible default; not backed by dedicated VRAM. */
    m_gttSize = 256ULL * 1024ULL * 1024ULL; /* 256 MiB GTT window */
    return memInitIGPU();
}

bool AMDRM::memInitIGPU() {
    /* No VRAM: FB location collapses; aperture covers system memory. */
    m_vramSize = 0;

    /* MC_VM_FB_LOCATION_BASE/TOP: no dedicated framebuffer. */
    wreg(mmMC_VM_FB_LOCATION_BASE, 0);
    wreg(mmMC_VM_FB_LOCATION_TOP, 0);
    wreg(mmMC_VM_FB_OFFSET, 0);

    /* System aperture: all of system memory reachable. */
    wreg(mmMC_VM_SYSTEM_APERTURE_LOW_ADDR, 0);
    wreg(mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR, 0xFFFFFFFFu);
    wreg(mmMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR, 0);

    /* AGP aperture disabled / equal to system aperture. */
    wreg(mmMC_VM_AGP_BASE, 0);
    wreg(mmMC_VM_AGP_TOP, 0);

    return true;
}

void AMDRM::memShutdown() {
    gartTeardown();
    m_vramSize = 0;
    m_gttSize = 0;
    m_hasVRAM = false;
}

bool AMDRM::gartSetup() {
    if (!m_mmio) return false;
    if (m_gartReady) return true;

    m_gartSize = kGartDefaultSize;
    uint64_t tableBytes = (m_gartSize / kPageSize) * 8ULL; /* 8-byte PTEs */
    tableBytes = amdrm_align_up(tableBytes, kPageSize);

    m_gartMem = IOBufferMemoryDescriptor::withCapacity((vm_size_t)tableBytes,
                                                       kIODirectionNone,
                                                       true /* contiguous */);
    if (!m_gartMem) return false;
    if (m_gartMem->prepare(kIODirectionNone) != kIOReturnSuccess) {
        m_gartMem->release(); m_gartMem = nullptr; return false;
    }

    m_gartTable = (uint64_t *)m_gartMem->getBytesNoCopy();
    if (!m_gartTable) { m_gartMem->release(); m_gartMem = nullptr; return false; }
    memset(m_gartTable, 0, (size_t)tableBytes);

    m_gartPhys = (uint64_t)m_gartMem->getPhysicalAddress();
    m_gartGPUAddr = m_gartPhys; /* GART table phys; VA mapping installed below */
    m_gartEntries = (uint32_t)(m_gartSize / kPageSize);
    m_gartVA = 0;               /* GPU VA 0..gartSize-1 maps into GTT */
    m_gartNextVA = m_gartSize;  /* allocate GPU VAs above the table region */

    /* Install page table base. */
    wreg(mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32, (uint32_t)(m_gartPhys & 0xFFFFFFFFu));
    wreg(mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32, (uint32_t)(m_gartPhys >> 32));

    /* Page table covers [0, gartSize). */
    wreg(mmVM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32, 0);
    wreg(mmVM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32, 0);
    uint64_t endAddr = (m_gartSize / kPageSize); /* page count */
    wreg(mmVM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32, (uint32_t)(endAddr & 0xFFFFFFFFu));
    wreg(mmVM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32, (uint32_t)(endAddr >> 32));

    wreg(mmVM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR, 0);
    wreg(mmVM_CONTEXT0_CNTL, kVM_CONTEXT0_ENABLE | kVM_CONTEXT0_PAGE_TABLE_DEPTH);
    wreg(mmVM_L2_CNTL, rreg(mmVM_L2_CNTL)); /* read-modify-write preserve */

    /* Memory controller aperture for iGPU. */
    wreg(mmMC_VM_SYSTEM_APERTURE_LOW_ADDR, 0);
    wreg(mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR, 0xFFFFFFFFu);
    wreg(mmMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR, 0);
    wreg(mmMC_VM_AGP_BASE, 0);
    wreg(mmMC_VM_AGP_TOP, 0);

    gartFlush();
    m_gartReady = true;
    return true;
}

void AMDRM::gartTeardown() {
    if (m_gartMem) {
        if (m_gartTable) { memset(m_gartTable, 0, (m_gartSize / kPageSize) * 8); gartFlush(); }
        m_gartMem->complete(kIODirectionNone);
        m_gartMem->release();
        m_gartMem = nullptr;
    }
    m_gartTable = nullptr;
    m_gartPhys = 0;
    m_gartReady = false;
}

bool AMDRM::gartInsert(uint64_t gpuAddr, uint64_t physAddr, uint32_t pages) {
    if (!m_gartReady || !m_gartTable) return false;
    uint32_t base = (uint32_t)(gpuAddr >> kPageShift);
    if (base + pages > m_gartEntries) return false;
    uint64_t flags = kGART_PTE_VALID | kGART_PTE_SYSTEM | kGART_PTE_WRITEABLE |
                     kGART_PTE_READABLE | kGART_PTE_SNOOPED;
    for (uint32_t i = 0; i < pages; i++) {
        uint64_t phys = physAddr + (uint64_t)i * kPageSize;
        m_gartTable[base + i] = (phys & ~(uint64_t)kPageMask) | flags;
    }
    __sync_synchronize();
    gartFlush();
    return true;
}

bool AMDRM::gartRemove(uint64_t gpuAddr, uint32_t pages) {
    if (!m_gartReady || !m_gartTable) return false;
    uint32_t base = (uint32_t)(gpuAddr >> kPageShift);
    if (base + pages > m_gartEntries) return false;
    for (uint32_t i = 0; i < pages; i++) m_gartTable[base + i] = 0;
    __sync_synchronize();
    gartFlush();
    return true;
}

uint64_t AMDRM::gartAllocVA(uint64_t size) {
    uint64_t aligned = amdrm_align_up(size, kPageSize);
    uint64_t va = m_gartNextVA;
    m_gartNextVA += aligned;
    return va;
}

void AMDRM::gartFlush() {
    if (!m_mmio) return;
    /* invalidate VM page tables */
    wreg(mmVM_INVALIDATE_ENG0_REQ, 0x1);
    for (uint32_t i = 0; i < 10000; i++) {
        if (rreg(mmVM_INVALIDATE_ENG0_ACK) & 0x1) break;
    }
    wreg(mmVM_INVALIDATE_ENG0_REQ, 0x0);
    __sync_synchronize();
}

/* ------------------------------ PSP stub -------------------------------- */

bool AMDRM::pspInit() {
    /* Real PSP bring-up would ring the PSP OS, load TOS/SOS, etc. Stub here. */
    m_pspReady = false;

    /* If MMIO is mapped, poke PSP fence regs non-destructively (read-only check). */
    if (m_mmio) {
        (void)rreg(kPSP_C2PMSG_FENCE);
        (void)rreg(kPSP_C2PMSG_RESPONSE);
    }

    /* Load firmware stubs by name. */
    pspLoadFirmwareStub(kPSPFirmwareSOS);
    pspLoadFirmwareStub(kPSPFirmwareTOS);
    pspLoadFirmwareStub(kPSPFirmwareASD);
    pspLoadFirmwareStub(kPSPFirmwareTA);
    pspLoadFirmwareStub(kGFXFirmwarePFP);
    pspLoadFirmwareStub(kGFXFirmwareME);
    pspLoadFirmwareStub(kGFXFirmwareMEC);
    pspLoadFirmwareStub(kGFXFirmwareMEC2);
    pspLoadFirmwareStub(kGFXFirmwareCE);
    pspLoadFirmwareStub(kGFXFirmwareRLC);
    pspLoadFirmwareStub(kGFXFirmwareIMU);
    pspLoadFirmwareStub(kGFXFirmwareSMU);
    pspLoadFirmwareStub(kSDMAFirmware);
    pspLoadFirmwareStub(kVCNFirmware);
    pspLoadFirmwareStub(kDMCUBFirmware);

    m_pspReady = true; /* stub */
    return true;
}

void AMDRM::pspShutdown() { m_pspReady = false; }

bool AMDRM::pspLoadFirmware(const char *name, const void *data, size_t size) {
    /* Firmware loading stub. Real PSP would DMA `data` to PSP shared memory,
     * set PSP_C2PMSG args, ring PSP_C2PMSG_CMD, and wait for PSP_C2PMSG_FENCE. */
    if (!name) return false;
    (void)data; (void)size;
    AMDRM_LOG("PSP load firmware stub name=%s size=%zu\n", name, size);
    return true;
}

bool AMDRM::pspLoadFirmwareStub(const char *name) {
    if (!name) return false;
    AMDRM_LOG("PSP firmware stub name=%s\n", name);
    return true;
}

/* ------------------------------ SMU stub -------------------------------- */

bool AMDRM::smuInit() {
    /* SMU init stub. Real SMU would program MP1, wait C2PMSG, set driver
     * address, enable GFX, etc. */
    m_smuReady = false;
    if (m_mmio) {
        (void)rreg(mmMP1_C2PMSG_64);
        (void)rreg(mmMP1_C2PMSG_67);
    }
    uint32_t resp = 0;
    smuSendMessageStub(kSMU_MSG_Test, 0, &resp);
    smuSendMessageStub(kSMU_MSG_GetSmuVersion, 0, &resp);
    smuSendMessageStub(kSMU_MSG_PowerUpGfx, 0, &resp);
    m_smuReady = true; /* stub */
    return true;
}

void AMDRM::smuShutdown() {
    if (m_smuReady) {
        uint32_t resp = 0;
        smuSendMessageStub(kSMU_MSG_PowerDownGfx, 0, &resp);
    }
    m_smuReady = false;
}

bool AMDRM::smuSendMessage(uint32_t msg, uint32_t arg, uint32_t *resp) {
    return smuSendMessageStub(msg, arg, resp);
}

bool AMDRM::smuSendMessageStub(uint32_t msg, uint32_t arg, uint32_t *resp) {
    /* SMU message stub.
     * Real sequence:
     *   wreg(MP1_C2PMSG_69, arg);
     *   wreg(MP1_C2PMSG_67, msg);
     *   wait MP1_C2PMSG_64 == kSMU_RESP_OK;
     *   resp = rreg(MP1_C2PMSG_64 / MP1_C2PMSG_66...);
     */
    if (m_mmio) {
        /* If hardware is present, attempt non-destructive send pattern. */
        wreg(mmMP1_C2PMSG_69, arg);
        wreg(mmMP1_C2PMSG_67, msg);
        /* We don't block; stub returns synthetic OK. */
    }
    if (resp) *resp = kSMU_RESP_OK;
    AMDRM_LOG("SMU message stub msg=0x%x arg=0x%x\n", msg, arg);
    return true;
}

/* ------------------------------ DCN stub -------------------------------- */

bool AMDRM::dcnInit() {
    /* DCN (Display Core Next) init stub. */
    m_dcnReady = false;
    dcnDetectConnectors();
    m_dcnReady = true; /* stub */
    return true;
}

void AMDRM::dcnShutdown() { m_dcnReady = false; m_connectorCount = 0; }

bool AMDRM::dcnDetectConnectors() {
    /* Connector detection stub. Real DCN reads HPD pins, DDC/I2C, and
     * DCN HUBP/DPP registers. Radeon 610M typically exposes HDMI + DP/eDP. */
    memset(m_connectors, 0, sizeof(m_connectors));
    m_connectorCount = 0;

    /* Connector 0: eDP internal */
    {
        AMDRMConnector &c = m_connectors[m_connectorCount++];
        memset(&c, 0, sizeof(c));
        c.index = 0;
        c.type = kAMDRMConnectorEDP;
        c.status = kAMDRMConnectorUnknown;
        c.enabled = false;
        c.hasAudio = false;
        c.hpd = false;
        c.hpdPin = 0;
        c.ddcLine = 0;
        strncpy(c.name, "eDP-0", sizeof(c.name) - 1);
    }
    /* Connector 1: HDMI */
    {
        AMDRMConnector &c = m_connectors[m_connectorCount++];
        memset(&c, 0, sizeof(c));
        c.index = 1;
        c.type = kAMDRMConnectorHDMI;
        c.status = kAMDRMConnectorUnknown;
        c.enabled = false;
        c.hasAudio = true;
        c.hpd = true;
        c.hpdPin = 1;
        c.ddcLine = 1;
        strncpy(c.name, "HDMI-0", sizeof(c.name) - 1);
    }
    /* Connector 2: DisplayPort */
    {
        AMDRMConnector &c = m_connectors[m_connectorCount++];
        memset(&c, 0, sizeof(c));
        c.index = 2;
        c.type = kAMDRMConnectorDP;
        c.status = kAMDRMConnectorUnknown;
        c.enabled = false;
        c.hasAudio = true;
        c.hpd = true;
        c.hpdPin = 2;
        c.ddcLine = 2;
        strncpy(c.name, "DP-0", sizeof(c.name) - 1);
    }

    if (m_connectorCount > kMaxConnectors) m_connectorCount = kMaxConnectors;
    return true;
}

const AMDRMConnector *AMDRM::connector(uint32_t i) const {
    if (i >= m_connectorCount) return nullptr;
    return &m_connectors[i];
}

/* ------------------------------ GFX ring -------------------------------- */

bool AMDRM::gfxRingInit() { return ringInit(kRingBufferDefaultBytes, 0); }

bool AMDRM::ringInit(uint32_t ringBytes, uint32_t vmid) {
    if (!m_mmio) return false;
    if (m_ring.initialized) return true;

    if (m_ringLock) IOLockLock(m_ringLock);

    /* align + size */
    ringBytes = (uint32_t)amdrm_align_up(ringBytes, kRingBufferAlign);
    if (ringBytes < 4096) ringBytes = 4096;
    uint32_t ringDWORDs = ringBytes / 4;
    /* ringDWORDs must be power of two */
    uint32_t pow2 = 1;
    while (pow2 < ringDWORDs) pow2 <<= 1;
    ringDWORDs = pow2;
    ringBytes = ringDWORDs * 4;

    memset(&m_ring, 0, sizeof(m_ring));
    m_ring.ringBytes = ringBytes;
    m_ring.ringDWORDs = ringDWORDs;
    m_ring.ringMask = ringDWORDs - 1;
    m_ring.wptr = 0;
    m_ring.rptr = 0;
    m_ring.wptrHi = 0;
    m_ring.rptrHi = 0;
    m_ring.vmid = vmid;
    m_ring.doorbellOffset = 0;

    /* ring backing memory */
    m_ring.ringMem = IOBufferMemoryDescriptor::withCapacity((vm_size_t)ringBytes,
                                                            kIODirectionNone,
                                                            true /* contiguous */);
    if (!m_ring.ringMem) { if (m_ringLock) IOLockUnlock(m_ringLock); return false; }
    if (m_ring.ringMem->prepare(kIODirectionNone) != kIOReturnSuccess) {
        m_ring.ringMem->release(); m_ring.ringMem = nullptr;
        if (m_ringLock) IOLockUnlock(m_ringLock); return false;
    }
    m_ring.ringVirt = m_ring.ringMem->getBytesNoCopy();
    m_ring.ringPhys = (uint64_t)m_ring.ringMem->getPhysicalAddress();
    m_ring.ringGPUAddr = m_ring.ringPhys;
    if (!m_ring.ringVirt) {
        m_ring.ringMem->release(); m_ring.ringMem = nullptr;
        if (m_ringLock) IOLockUnlock(m_ringLock); return false;
    }
    memset(m_ring.ringVirt, 0, ringBytes);

    /* rptr shadow in system memory (CP_RB0_RPTR_ADDR target) */
    m_ring.rptrMem = IOBufferMemoryDescriptor::withCapacity(kPageSize, kIODirectionNone, true);
    if (!m_ring.rptrMem) { /* non-fatal */ }
    else {
        m_ring.rptrMem->prepare(kIODirectionNone);
        m_ring.rptrShadow = (volatile uint32_t *)m_ring.rptrMem->getBytesNoCopy();
        m_ring.rptrShadowPhys = (uint64_t)m_ring.rptrMem->getPhysicalAddress();
        m_ring.rptrShadowGPUAddr = m_ring.rptrShadowPhys;
        if (m_ring.rptrShadow) *m_ring.rptrShadow = 0;
    }

    /* fence scratch in system memory */
    m_ring.fenceMem = IOBufferMemoryDescriptor::withCapacity(kPageSize, kIODirectionNone, true);
    if (!m_ring.fenceMem) { /* non-fatal */ }
    else {
        m_ring.fenceMem->prepare(kIODirectionNone);
        m_ring.fenceVirt = (volatile uint32_t *)m_ring.fenceMem->getBytesNoCopy();
        m_ring.fencePhys = (uint64_t)m_ring.fenceMem->getPhysicalAddress();
        m_ring.fenceGPUAddr = m_ring.fencePhys;
        if (m_ring.fenceVirt) *m_ring.fenceVirt = 0;
    }
    m_ring.fenceSeqno = 0;

    /* ---- ring init registers (gfx10 CP) ---- */
    uint32_t rbCntl = 0;
    rbCntl |= (amdrm_log2u(ringDWORDs) & 0x3F) << kCP_RB0_CNTL_RB_BUFSZ_SHIFT; /* RB_BUFSZ = log2(dwords)-1? use log2 */
    rbCntl |= (2u << kCP_RB0_CNTL_RB_BLKSZ_SHIFT);                             /* RB_BLKSZ */
    rbCntl |= kCP_RB0_CNTL_RB_RPTR_WR_ENA;
    rbCntl |= kCP_RB0_CNTL_RB_PRIV;

    /* Real AMD gfx10 uses RB_BUFSZ = order_base_2(ring_size/4); set log2(dwords)-1. */
    uint32_t bufsz = amdrm_log2u(ringDWORDs);
    if (bufsz > 0) bufsz -= 1;
    rbCntl = (bufsz & 0x3F) << kCP_RB0_CNTL_RB_BUFSZ_SHIFT;
    rbCntl |= (2u << kCP_RB0_CNTL_RB_BLKSZ_SHIFT);
    rbCntl |= kCP_RB0_CNTL_RB_RPTR_WR_ENA;
    rbCntl |= kCP_RB0_CNTL_RB_PRIV;

    /* stop ring while programming */
    wreg(mmCP_RB0_ACTIVE, 0);
    wreg(mmCP_RB0_WPTR, 0);
    wreg(mmCP_RB0_RPTR, 0);
    wreg(mmCP_RB0_WPTR_HI, 0);
    wreg(mmCP_RB0_RPTR_HI, 0);

    wreg(mmCP_RB0_BASE, (uint32_t)(m_ring.ringGPUAddr >> 8));         /* 256-byte aligned base */
    wreg(mmCP_RB0_BASE_HI, (uint32_t)(m_ring.ringGPUAddr >> 32));

    if (m_ring.rptrShadowGPUAddr) {
        wreg(mmCP_RB0_RPTR_ADDR, (uint32_t)(m_ring.rptrShadowGPUAddr & 0xFFFFFFFCu));
        wreg(mmCP_RB0_RPTR_ADDR_HI, (uint32_t)(m_ring.rptrShadowGPUAddr >> 32));
    }

    /* wptr poll address */
    if (m_ring.ringGPUAddr) {
        wreg(mmCP_RB0_WPTR_POLL_ADDR_LO, (uint32_t)(m_ring.ringGPUAddr & 0xFFFFFFFCu));
        wreg(mmCP_RB0_WPTR_POLL_ADDR_HI, (uint32_t)(m_ring.ringGPUAddr >> 32));
    }
    wreg(mmCP_RB0_WPTR_POLL_CNTL, 0);

    wreg(mmCP_RB0_CNTL, rbCntl);
    wreg(mmCP_RB_VMID, vmid & 0xF);
    wreg(mmCP_RB0_WPTR, 0);
    wreg(mmCP_RB0_RPTR, 0);
    wreg(mmCP_RB0_ACTIVE, 1);

    m_ring.active = true;
    m_ring.initialized = true;
    __sync_synchronize();

    if (m_ringLock) IOLockUnlock(m_ringLock);
    return true;
}

void AMDRM::ringShutdown() {
    if (m_ringLock) IOLockLock(m_ringLock);
    if (m_mmio) {
        wreg(mmCP_RB0_ACTIVE, 0);
        wreg(mmCP_RB0_WPTR, 0);
        wreg(mmCP_RB0_RPTR, 0);
    }
    if (m_ring.ringMem) { m_ring.ringMem->complete(kIODirectionNone); m_ring.ringMem->release(); }
    if (m_ring.rptrMem) { m_ring.rptrMem->complete(kIODirectionNone); m_ring.rptrMem->release(); }
    if (m_ring.fenceMem) { m_ring.fenceMem->complete(kIODirectionNone); m_ring.fenceMem->release(); }
    memset(&m_ring, 0, sizeof(m_ring));
    if (m_ringLock) IOLockUnlock(m_ringLock);
}

void AMDRM::gfxRingShutdown() { ringShutdown(); }

uint32_t AMDRM::ringReadRptr() const {
    if (m_mmio) return rreg(mmCP_RB0_RPTR) & m_ring.ringMask;
    return m_ring.rptr;
}

uint32_t AMDRM::ringReadWptr() const {
    if (m_mmio) return rreg(mmCP_RB0_WPTR) & m_ring.ringMask;
    return m_ring.wptr;
}

uint32_t AMDRM::ringReadRptrShadow() const {
    if (m_ring.rptrShadow) return OSSwapLittleToHostInt32(*m_ring.rptrShadow) & m_ring.ringMask;
    return m_ring.rptr;
}

void AMDRM::ringWriteWptr(uint32_t wptr) {
    m_ring.wptr = wptr & m_ring.ringMask;
    if (m_mmio) { wreg(mmCP_RB0_WPTR, m_ring.wptr); wreg(mmCP_RB0_WPTR_HI, 0); }
    __sync_synchronize();
}

void AMDRM::ringWriteWptr64(uint64_t wptr) {
    m_ring.wptr = (uint32_t)(wptr & m_ring.ringMask);
    m_ring.wptrHi = (uint32_t)(wptr >> 32);
    if (m_mmio) { wreg(mmCP_RB0_WPTR, m_ring.wptr); wreg(mmCP_RB0_WPTR_HI, m_ring.wptrHi); }
    __sync_synchronize();
}

uint32_t AMDRM::ringUsed() const {
    uint32_t rptr = ringReadRptr();
    uint32_t wptr = m_ring.wptr;
    if (wptr >= rptr) return wptr - rptr;
    return m_ring.ringDWORDs - (rptr - wptr);
}

uint32_t AMDRM::ringFree() const {
    uint32_t used = ringUsed();
    if (m_ring.ringDWORDs == 0) return 0;
    return (m_ring.ringDWORDs - used) > 4 ? (m_ring.ringDWORDs - used - 4) : 0;
}

bool AMDRM::ringReserve(uint32_t dwords) {
    if (!m_ring.initialized) return false;
    return ringFree() >= dwords;
}

void AMDRM::ringWrite(uint32_t value) {
    if (!m_ring.initialized || !m_ring.ringVirt) return;
    volatile uint32_t *ring = (volatile uint32_t *)m_ring.ringVirt;
    ring[m_ring.wptr & m_ring.ringMask] = OSSwapHostToLittleInt32(value);
    m_ring.wptr = (m_ring.wptr + 1) & m_ring.ringMask;
}

void AMDRM::ringWrite64(uint64_t value) {
    ringWrite((uint32_t)(value & 0xFFFFFFFFu));
    ringWrite((uint32_t)(value >> 32));
}

void AMDRM::ringAdvance() {
    if (!m_ring.initialized) return;
    __sync_synchronize();
    m_ring.wptr &= m_ring.ringMask;
    if (m_mmio) {
        wreg(mmCP_RB0_WPTR, m_ring.wptr);
        wreg(mmCP_RB0_WPTR_HI, m_ring.wptrHi);
    }
    __sync_synchronize();
}

void AMDRM::ringAdvanceDWORDs(uint32_t dwords) {
    if (!m_ring.initialized) return;
    m_ring.wptr = (m_ring.wptr + dwords) & m_ring.ringMask;
    ringAdvance();
}

bool AMDRM::ringIdle() const {
    if (!m_ring.initialized) return true;
    uint32_t rptr = ringReadRptr();
    uint32_t wptr = m_ring.wptr;
    bool ptrsEq = (rptr == wptr);
    bool hwIdle = true;
    if (m_mmio) {
        uint32_t status = rreg(mmGRBM_STATUS);
        hwIdle = ((status & kGRBM_IDLE_MASK) == 0);
    }
    return ptrsEq && hwIdle;
}

bool AMDRM::waitRingIdle(uint64_t timeoutMs) {
    if (!m_ring.initialized) return true;
    uint64_t waited = 0;
    while (!ringIdle()) {
        IOSleep(1);
        waited++;
        if (timeoutMs != 0 && waited >= timeoutMs) return false;
    }
    return true;
}

/* ----------------------------- submitIB --------------------------------- */

IOReturn AMDRM::emitPacket(uint8_t opcode, uint16_t count) {
    if (!m_ring.initialized) return kIOReturnNotReady;
    if (!ringReserve(1u + count)) return kIOReturnNoMemory;
    ringWrite(pm4Packet3(opcode, count));
    return kIOReturnSuccess;
}

IOReturn AMDRM::emitNOP(uint32_t nopDWORDs) {
    if (nopDWORDs == 0) nopDWORDs = 1;
    if (!ringReserve(nopDWORDs)) return kIOReturnNoMemory;
    ringWrite(pm4Packet3(PKT3_NOP, (uint16_t)(nopDWORDs - 1)));
    for (uint32_t i = 1; i < nopDWORDs; i++) ringWrite(0);
    ringAdvance();
    return kIOReturnSuccess;
}

IOReturn AMDRM::emitWriteData(uint64_t dstAddr, uint32_t value) {
    return emitWriteData(dstAddr, &value, 1);
}

IOReturn AMDRM::emitWriteData(uint64_t dstAddr, const uint32_t *data, uint32_t dwords) {
    if (!m_ring.initialized) return kIOReturnNotReady;
    uint32_t total = 1 + 4 + dwords;
    if (!ringReserve(total)) return kIOReturnNoMemory;
    ringWrite(pm4Packet3(PKT3_WRITE_DATA, (uint16_t)(3 + dwords)));
    ringWrite(kWRITE_DATA_DST_SEL_MEMORY | kWRITE_DATA_WR_CONFIRM | kWRITE_DATA_ENGINE_ME);
    ringWrite(0); /* cache policy */
    ringWrite((uint32_t)(dstAddr & 0xFFFFFFFFu));
    ringWrite((uint32_t)(dstAddr >> 32));
    for (uint32_t i = 0; i < dwords; i++) ringWrite(data ? data[i] : 0u);
    ringAdvance();
    return kIOReturnSuccess;
}

IOReturn AMDRM::emitCopyData(uint64_t srcAddr, uint64_t dstAddr, bool srcImmediate) {
    if (!m_ring.initialized) return kIOReturnNotReady;
    if (!ringReserve(6)) return kIOReturnNoMemory;
    uint32_t srcSel = srcImmediate ? kCOPY_DATA_SRC_SEL_IMM_DATA : kCOPY_DATA_SRC_SEL_MEMORY;
    ringWrite(pm4Packet3(PKT3_COPY_DATA, 4));
    ringWrite(srcSel | (kCOPY_DATA_DST_SEL_MEMORY << 8) | kCOPY_DATA_WR_CONFIRM | kCOPY_DATA_ENGINE_ME);
    ringWrite((uint32_t)(srcAddr & 0xFFFFFFFFu));
    ringWrite((uint32_t)(srcAddr >> 32));
    ringWrite((uint32_t)(dstAddr & 0xFFFFFFFFu));
    ringWrite((uint32_t)(dstAddr >> 32));
    ringAdvance();
    return kIOReturnSuccess;
}

IOReturn AMDRM::emitCopyDataImmediate(uint32_t imm, uint64_t dstAddr) {
    return emitCopyData((uint64_t)imm, dstAddr, true);
}

IOReturn AMDRM::emitIndirectBuffer(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs, uint32_t vmid) {
    return submitIB(ibGPUAddr, ibSizeDWORDs, vmid);
}

IOReturn AMDRM::submitIB(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs, uint32_t vmid) {
    return submitIB(ibGPUAddr, ibSizeDWORDs, vmid, 0, 0);
}

IOReturn AMDRM::submitIB(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs, uint32_t vmid,
                         uint64_t fenceAddr, uint32_t fenceValue) {
    if (!m_ring.initialized) return kIOReturnNotReady;
    if (m_ringLock) IOLockLock(m_ringLock);

    uint32_t fenceDWORDs = fenceAddr ? (1 + 4 + 1) : 0; /* PKT3 + 4 + data */
    uint32_t total = 4 + fenceDWORDs;
    if (!ringReserve(total)) { if (m_ringLock) IOLockUnlock(m_ringLock); return kIOReturnNoMemory; }

    /* PKT3_INDIRECT_BUFFER */
    ringWrite(pm4Packet3(PKT3_INDIRECT_BUFFER, 2));
    ringWrite((uint32_t)(ibGPUAddr & 0xFFFFFFFFu));                 /* IB_BASE_LO */
    ringWrite((uint32_t)((ibGPUAddr >> 32) & kIB_BASE_HI_MASK));    /* IB_BASE_HI */
    ringWrite((ibSizeDWORDs & kIB_SIZE_MASK) | ((vmid & kIB_VMID_MASK) << kIB_VMID_SHIFT));

    /* optional fence WRITE_DATA */
    if (fenceAddr) {
        uint32_t fv = fenceValue ? fenceValue : ++m_fenceSeqno;
        ringWrite(pm4Packet3(PKT3_WRITE_DATA, 3 + 1));
        ringWrite(kWRITE_DATA_DST_SEL_MEMORY | kWRITE_DATA_WR_CONFIRM | kWRITE_DATA_ENGINE_ME);
        ringWrite(0);
        ringWrite((uint32_t)(fenceAddr & 0xFFFFFFFFu));
        ringWrite((uint32_t)(fenceAddr >> 32));
        ringWrite(fv);
        m_lastFenceAddr = fenceAddr;
        m_lastFenceValue = fv;
        m_fenceSeqno = fv;
    }

    ringAdvance();
    if (m_ringLock) IOLockUnlock(m_ringLock);
    return kIOReturnSuccess;
}

IOReturn AMDRM::submitIBWithFence(uint64_t ibGPUAddr, uint32_t ibSizeDWORDs,
                                  uint32_t vmid, AMDRMFence *fence) {
    uint64_t fenceAddr = fence ? fence->address() : 0;
    uint32_t fenceValue = fence ? (uint32_t)fence->value() : 1;
    if (fence && m_ring.fenceGPUAddr && fenceAddr == 0) {
        fence->setAddress(m_ring.fenceGPUAddr);
        fenceAddr = m_ring.fenceGPUAddr;
    }
    IOReturn r = submitIB(ibGPUAddr, ibSizeDWORDs, vmid, fenceAddr, fenceValue);
    return r;
}

/* -------------------------------- fence --------------------------------- */

bool AMDRM::emitFence(uint64_t fenceAddr, uint32_t fenceValue) {
    if (!m_ring.initialized || !fenceAddr) return false;
    IOReturn r = emitWriteData(fenceAddr, &fenceValue, 1);
    if (r != kIOReturnSuccess) return false;
    m_lastFenceAddr = fenceAddr;
    m_lastFenceValue = fenceValue;
    m_fenceSeqno++;
    checkFences();
    return true;
}

AMDRMFence *AMDRM::createFence() {
    if (m_fenceLock) IOLockLock(m_fenceLock);
    AMDRMFence *f = new AMDRMFence();
    if (!f) { if (m_fenceLock) IOLockUnlock(m_fenceLock); return nullptr; }
    uint64_t addr = m_ring.fenceGPUAddr ? m_ring.fenceGPUAddr : 0;
    uint32_t value = ++m_fenceSeqno;
    if (!f->init(addr, value)) { delete f; if (m_fenceLock) IOLockUnlock(m_fenceLock); return nullptr; }
    for (uint32_t i = 0; i < kMaxFences; i++) {
        if (!m_fences[i]) { m_fences[i] = f; m_fenceCount++; break; }
    }
    if (m_fenceLock) IOLockUnlock(m_fenceLock);
    return f;
}

void AMDRM::destroyFence(AMDRMFence *fence) {
    if (!fence) return;
    if (m_fenceLock) IOLockLock(m_fenceLock);
    for (uint32_t i = 0; i < kMaxFences; i++) {
        if (m_fences[i] == fence) { m_fences[i] = nullptr; if (m_fenceCount) m_fenceCount--; break; }
    }
    if (m_fenceLock) IOLockUnlock(m_fenceLock);
    fence->destroy();
    delete fence;
}

bool AMDRM::signalFence(AMDRMFence *fence, uint64_t completedValue) {
    if (!fence) return false;
    uint64_t val = completedValue ? completedValue : fence->value();
    /* write GPU-visible memory then wake waiters */
    uint64_t addr = fence->address();
    if (addr) {
        volatile uint32_t *mem = (volatile uint32_t *)(uintptr_t)addr;
        *mem = OSSwapHostToLittleInt32((uint32_t)val);
        __sync_synchronize();
    }
    fence->signal(val);
    return true;
}

bool AMDRM::waitFence(AMDRMFence *fence, uint64_t timeoutMs) {
    if (!fence) return false;
    /* first check GPU memory */
    if (fence->checkMemory()) return true;
    return fence->wait(timeoutMs);
}

bool AMDRM::waitFenceAddress(uint64_t fenceAddr, uint32_t value, uint64_t timeoutMs) {
    if (!fenceAddr) return false;
    volatile uint32_t *mem = (volatile uint32_t *)(uintptr_t)fenceAddr;
    uint64_t waited = 0;
    while (waited <= timeoutMs) {
        uint32_t v = OSSwapLittleToHostInt32(*mem);
        if (v >= value) return true;
        IOSleep(1);
        waited++;
        if (timeoutMs != 0 && waited >= timeoutMs) break;
    }
    uint32_t v = OSSwapLittleToHostInt32(*mem);
    return v >= value;
}

void AMDRM::checkFences() {
    if (m_fenceLock) IOLockLock(m_fenceLock);
    for (uint32_t i = 0; i < kMaxFences; i++) {
        if (m_fences[i]) m_fences[i]->checkMemory();
    }
    /* ring fence scratch */
    if (m_ring.fenceVirt) {
        /* no-op; per-fence addresses checked above */
    }
    if (m_fenceLock) IOLockUnlock(m_fenceLock);
}

/* --------------------------- GEM-like BO -------------------------------- */

IOReturn AMDRM::allocBO(uint64_t size, uint32_t flags, AMDRMBufferObject *out) {
    if (!out) return kIOReturnBadArgument;
    memset(out, 0, sizeof(*out));
    if (size == 0) return kIOReturnBadArgument;

    uint64_t alignedSize = amdrm_align_up(size, kPageSize);
    if (alignedSize < size) return kIOReturnNoMemory; /* overflow */

    IOBufferMemoryDescriptor *mem =
        IOBufferMemoryDescriptor::withCapacity((vm_size_t)alignedSize,
                                               kIODirectionNone,
                                               (flags & kAMDRMBOContiguous) ? true : true);
    if (!mem) return kIOReturnNoMemory;
    if (mem->prepare(kIODirectionNone) != kIOReturnSuccess) {
        mem->release();
        return kIOReturnNoMemory;
    }

    void *cpu = mem->getBytesNoCopy();
    if (!cpu) { mem->complete(kIODirectionNone); mem->release(); return kIOReturnNoMemory; }
    memset(cpu, 0, (size_t)alignedSize);

    uint64_t phys = (uint64_t)mem->getPhysicalAddress();

    if (m_lock) IOLockLock(m_lock);

    uint32_t slot = kMaxBOs;
    for (uint32_t i = 0; i < kMaxBOs; i++) {
        if (!m_bos[i].inUse) { slot = i; break; }
    }
    if (slot == kMaxBOs) {
        if (m_lock) IOLockUnlock(m_lock);
        mem->complete(kIODirectionNone); mem->release();
        return kIOReturnNoMemory;
    }

    AMDRMBufferObject &bo = m_bos[slot];
    memset(&bo, 0, sizeof(bo));
    bo.handle = m_nextBOHandle++;
    bo.size = alignedSize;
    bo.cpuAddr = (uint64_t)(uintptr_t)cpu;
    bo.physAddr = phys;
    bo.flags = flags;
    bo.refcount = 1;
    bo.pinned = (flags & kAMDRMBOPinned) != 0;
    bo.mapped = false;
    bo.inUse = true;
    bo.mem = mem;
    bo.map = nullptr;
    bo.gartPages = (uint32_t)(alignedSize / kPageSize);

    /* GART insert; GPU VA = physical (iGPU GTT) but install PTE too. */
    uint64_t gpuAddr = phys;
    if (m_gartReady) {
        /* map 1:1 phys in GTT; also allocate a GART VA alias if needed */
        gpuAddr = phys;
        gartInsert(phys, phys, bo.gartPages);
    }
    bo.gpuAddr = gpuAddr;

    m_boCount++;
    *out = bo;

    if (m_lock) IOLockUnlock(m_lock);
    return kIOReturnSuccess;
}

IOReturn AMDRM::freeBO(uint64_t handle) {
    if (m_lock) IOLockLock(m_lock);
    for (uint32_t i = 0; i < kMaxBOs; i++) {
        if (m_bos[i].inUse && m_bos[i].handle == handle) {
            AMDRMBufferObject &bo = m_bos[i];
            if (m_gartReady && bo.gartPages) gartRemove(bo.gpuAddr, bo.gartPages);
            if (bo.map) { bo.map->release(); bo.map = nullptr; }
            if (bo.mem) { bo.mem->complete(kIODirectionNone); bo.mem->release(); bo.mem = nullptr; }
            memset(&bo, 0, sizeof(bo));
            if (m_boCount) m_boCount--;
            if (m_lock) IOLockUnlock(m_lock);
            return kIOReturnSuccess;
        }
    }
    if (m_lock) IOLockUnlock(m_lock);
    return kIOReturnNotFound;
}

IOReturn AMDRM::mapBO(uint64_t handle, IOMemoryDescriptor **memory,
                      uint64_t *cpuAddr, uint64_t *size) {
    if (!memory) return kIOReturnBadArgument;
    if (m_lock) IOLockLock(m_lock);
    for (uint32_t i = 0; i < kMaxBOs; i++) {
        if (m_bos[i].inUse && m_bos[i].handle == handle) {
            AMDRMBufferObject &bo = m_bos[i];
            if (!bo.mem) { if (m_lock) IOLockUnlock(m_lock); return kIOReturnNotReady; }
            bo.mem->retain();
            *memory = bo.mem;
            if (cpuAddr) *cpuAddr = bo.cpuAddr;
            if (size) *size = bo.size;
            bo.mapped = true;
            bo.refcount++;
            if (m_lock) IOLockUnlock(m_lock);
            return kIOReturnSuccess;
        }
    }
    if (m_lock) IOLockUnlock(m_lock);
    return kIOReturnNotFound;
}

IOReturn AMDRM::unmapBO(uint64_t handle) {
    if (m_lock) IOLockLock(m_lock);
    for (uint32_t i = 0; i < kMaxBOs; i++) {
        if (m_bos[i].inUse && m_bos[i].handle == handle) {
            AMDRMBufferObject &bo = m_bos[i];
            bo.mapped = false;
            if (bo.refcount > 1) bo.refcount--;
            if (m_lock) IOLockUnlock(m_lock);
            return kIOReturnSuccess;
        }
    }
    if (m_lock) IOLockUnlock(m_lock);
    return kIOReturnNotFound;
}

IOReturn AMDRM::retainBO(uint64_t handle) {
    if (m_lock) IOLockLock(m_lock);
    AMDRMBufferObject *bo = findBO(handle);
    if (bo) bo->refcount++;
    if (m_lock) IOLockUnlock(m_lock);
    return bo ? kIOReturnSuccess : kIOReturnNotFound;
}

IOReturn AMDRM::releaseBO(uint64_t handle) {
    /* GEM-like release; actually free when refcount drops. */
    if (m_lock) IOLockLock(m_lock);
    AMDRMBufferObject *bo = findBO(handle);
    if (!bo) { if (m_lock) IOLockUnlock(m_lock); return kIOReturnNotFound; }
    if (bo->refcount > 1) { bo->refcount--; if (m_lock) IOLockUnlock(m_lock); return kIOReturnSuccess; }
    uint64_t h = bo->handle;
    if (m_lock) IOLockUnlock(m_lock);
    return freeBO(h);
}

AMDRMBufferObject *AMDRM::findBO(uint64_t handle) {
    for (uint32_t i = 0; i < kMaxBOs; i++) {
        if (m_bos[i].inUse && m_bos[i].handle == handle) return &m_bos[i];
    }
    return nullptr;
}

/* ---------------------- work loop + command gate ------------------------ */

IOReturn AMDRM::runGated(IOCommandGate::Action action, void *arg0, void *arg1, void *arg2, void *arg3) {
    if (!m_commandGate) return kIOReturnNotReady;
    return m_commandGate->runAction(action, arg0, arg1, arg2, arg3);
}

IOReturn AMDRM::gatedSubmitIB(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3) {
    AMDRM *drv = OSDynamicCast(AMDRM, owner);
    if (!drv) return kIOReturnBadArgument;
    uint64_t ibAddr = (uint64_t)(uintptr_t)arg0;
    uint32_t ibSize = (uint32_t)(uintptr_t)arg1;
    uint32_t vmid = (uint32_t)(uintptr_t)arg2;
    (void)arg3;
    return drv->submitIB(ibAddr, ibSize, vmid);
}

IOReturn AMDRM::gatedAllocBO(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3) {
    AMDRM *drv = OSDynamicCast(AMDRM, owner);
    if (!drv) return kIOReturnBadArgument;
    uint64_t size = (uint64_t)(uintptr_t)arg0;
    uint32_t flags = (uint32_t)(uintptr_t)arg1;
    AMDRMBufferObject *out = (AMDRMBufferObject *)arg2;
    (void)arg3;
    return drv->allocBO(size, flags, out);
}

IOReturn AMDRM::gatedFreeBO(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3) {
    AMDRM *drv = OSDynamicCast(AMDRM, owner);
    if (!drv) return kIOReturnBadArgument;
    uint64_t handle = (uint64_t)(uintptr_t)arg0;
    (void)arg1; (void)arg2; (void)arg3;
    return drv->freeBO(handle);
}

IOReturn AMDRM::gatedWaitFence(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3) {
    AMDRM *drv = OSDynamicCast(AMDRM, owner);
    if (!drv) return kIOReturnBadArgument;
    AMDRMFence *fence = (AMDRMFence *)arg0;
    uint64_t timeout = (uint64_t)(uintptr_t)arg1;
    (void)arg2; (void)arg3;
    return drv->waitFence(fence, timeout) ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn AMDRM::gatedGetInfo(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3) {
    AMDRM *drv = OSDynamicCast(AMDRM, owner);
    if (!drv) return kIOReturnBadArgument;
    AMDRMInfo *info = (AMDRMInfo *)arg0;
    (void)arg1; (void)arg2; (void)arg3;
    return drv->getInfo(info);
}

/* ------------------------------ interrupt ------------------------------- */

void AMDRM::interruptHandler(OSObject *owner, IOInterruptEventSource *sender, int count) {
    AMDRM *drv = OSDynamicCast(AMDRM, owner);
    if (!drv) return;
    (void)sender; (void)count;
    /* Real AMD interrupt ack would clear IRQSTATUS etc.; here signal fences. */
    drv->checkFences();
}

/* ------------------------------- info ----------------------------------- */

void AMDRM::fillInfo(AMDRMInfo *info) const {
    if (!info) return;
    memset(info, 0, sizeof(*info));
    info->vendorID = m_vendorID;
    info->deviceID = m_deviceID;
    info->revisionID = m_revisionID;
    info->gfxIPMajor = m_gfxIPMajor;
    info->gfxIPMinor = m_gfxIPMinor;
    info->gfxIPRevision = m_gfxIPRevision;
    info->gfxIPVersion = AMD_GFX10_3_IP_VERSION;
    info->isIGPU = m_isIGPU ? 1 : 0;
    info->hasVRAM = m_hasVRAM ? 1 : 0;
    info->vramSize = m_vramSize;
    info->gttSize = m_gttSize;
    info->gartSize = m_gartSize;
    info->mmioSize = m_mmioSize;
    info->ringGPUAddr = m_ring.ringGPUAddr;
    info->ringPhys = m_ring.ringPhys;
    info->ringSizeBytes = m_ring.ringBytes;
    info->ringDWORDs = m_ring.ringDWORDs;
    info->ringWptr = m_ring.wptr;
    info->ringRptr = ringReadRptr();
    info->numBO = m_boCount;
    info->numConnectors = m_connectorCount;
    info->pspReady = m_pspReady ? 1 : 0;
    info->smuReady = m_smuReady ? 1 : 0;
    info->dcnReady = m_dcnReady ? 1 : 0;
}

IOReturn AMDRM::getInfo(AMDRMInfo *info) const {
    if (!info) return kIOReturnBadArgument;
    fillInfo(info);
    return kIOReturnSuccess;
}

/* ----------------------------- user-client hooks ------------------------ */

IOReturn AMDRM::ucAllocBO(task_t task, uint64_t size, uint32_t flags, AMDRMBODesc *out) {
    (void)task;
    if (!out) return kIOReturnBadArgument;
    AMDRMBufferObject bo;
    memset(&bo, 0, sizeof(bo));
    IOReturn r = runGated(&AMDRM::gatedAllocBO, (void *)(uintptr_t)size,
                          (void *)(uintptr_t)flags, &bo, nullptr);
    if (r != kIOReturnSuccess) {
        /* fall back to direct */
        r = allocBO(size, flags, &bo);
        if (r != kIOReturnSuccess) return r;
    }
    memset(out, 0, sizeof(*out));
    out->handle = bo.handle;
    out->size = bo.size;
    out->gpuAddr = bo.gpuAddr;
    out->cpuAddr = bo.cpuAddr;
    out->physAddr = bo.physAddr;
    out->flags = bo.flags;
    return kIOReturnSuccess;
}

IOReturn AMDRM::ucFreeBO(uint64_t handle) {
    return runGated(&AMDRM::gatedFreeBO, (void *)(uintptr_t)handle, nullptr, nullptr, nullptr);
}

IOReturn AMDRM::ucMapBO(uint64_t handle, IOMemoryDescriptor **memory,
                        uint64_t *cpuAddr, uint64_t *size) {
    return mapBO(handle, memory, cpuAddr, size);
}

IOReturn AMDRM::ucSubmitIB(const AMDRMSubmitIB *submit) {
    if (!submit) return kIOReturnBadArgument;
    /* run on command gate */
    IOReturn r = runGated(&AMDRM::gatedSubmitIB,
                          (void *)(uintptr_t)submit->ibGPUAddr,
                          (void *)(uintptr_t)(uint32_t)submit->ibSizeDWORDs,
                          (void *)(uintptr_t)(uint32_t)submit->vmid,
                          nullptr);
    if (r != kIOReturnSuccess) return r;
    /* optional fence */
    if (submit->fenceAddr) {
        emitFence(submit->fenceAddr, submit->fenceValue ? submit->fenceValue : 1);
    }
    return kIOReturnSuccess;
}

IOReturn AMDRM::ucWaitFence(AMDRMWaitFence *wf) {
    if (!wf) return kIOReturnBadArgument;
    uint64_t addr = wf->fenceAddr;
    uint32_t value = (uint32_t)(wf->value ? wf->value : 1);
    uint32_t timeout = wf->timeoutMs;
    bool ok;
    if (addr) {
        ok = waitFenceAddress(addr, value, timeout);
    } else {
        /* use last submitted fence */
        ok = waitFenceAddress(m_lastFenceAddr, m_lastFenceValue, timeout);
    }
    wf->completed = ok ? value : 0;
    wf->signaled = ok ? 1 : 0;
    return ok ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn AMDRM::ucGetInfo(AMDRMInfo *info) {
    return runGated(&AMDRM::gatedGetInfo, info, nullptr, nullptr, nullptr);
}

/* ----------------------------- newUserClient ---------------------------- */

IOReturn AMDRM::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                              OSDictionary *properties, IOUserClient **handler) {
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;

    AMDRMUserClient *client = OSTypeAlloc(AMDRMUserClient);
    if (!client) return kIOReturnNoMemory;

    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }

    *handler = client;
    return kIOReturnSuccess;
}

/* -------------------------------- start --------------------------------- */

bool AMDRM::start(IOService *provider) {
    if (!IOService::start(provider)) return false;

    m_terminated = false;

    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        AMDRM_LOG("provider is not IOPCIDevice\n");
        return false;
    }

    if (!initPCI(pci)) return false;
    if (!mapBAR0()) return false;
    if (!identifyGPU()) {
        AMDRM_LOG("not AMD vendor\n");
        return false;
    }
    if (!isRadeon610M()) {
        /* accept any AMD gfx1036; warn if not exactly 1002:1681 */
        AMDRM_LOG("warning: not exactly 1002:1681 (got %04x:%04x)\n",
                  m_vendorID, m_deviceID);
    }

    /* work loop + command gate */
    m_workLoop = IOWorkLoop::workLoop();
    if (!m_workLoop) return false;
    m_commandGate = IOCommandGate::commandGate(this, nullptr);
    if (!m_commandGate) return false;
    if (m_workLoop->addEventSource(m_commandGate) != kIOReturnSuccess) return false;

    /* interrupt event source (optional) */
    m_interrupt = IOInterruptEventSource::interruptEventSource(this,
                                                              &AMDRM::interruptHandler,
                                                              m_pci, 0);
    if (m_interrupt) {
        if (m_workLoop->addEventSource(m_interrupt) == kIOReturnSuccess) {
            m_interrupt->enable();
        } else {
            m_interrupt->release();
            m_interrupt = nullptr;
        }
    }

    /* memory controller + GART (iGPU GTT in system memory; no VRAM) */
    memInit();
    gartSetup();

    /* PSP + SMU stubs */
    pspInit();
    smuInit();

    /* real GFX ring */
    if (!gfxRingInit()) {
        AMDRM_LOG("gfx ring init failed\n");
        return false;
    }

    /* DCN display stub + connector detection */
    dcnInit();

    m_started = true;
    registerService();
    AMDRM_LOG("started Radeon 610M gfx1036 1002:%04x\n", m_deviceID);
    return true;
}

void AMDRM::stop(IOService *provider) {
    m_started = false;

    gfxRingShutdown();
    dcnShutdown();
    smuShutdown();
    pspShutdown();
    memShutdown();
    gartTeardown();

    if (m_interrupt) {
        m_interrupt->disable();
        if (m_workLoop) m_workLoop->removeEventSource(m_interrupt);
        m_interrupt->release();
        m_interrupt = nullptr;
    }
    if (m_commandGate) {
        if (m_workLoop) m_workLoop->removeEventSource(m_commandGate);
        m_commandGate->release();
        m_commandGate = nullptr;
    }
    if (m_workLoop) { m_workLoop->release(); m_workLoop = nullptr; }

    unmapBAR0();
    teardownPCI();

    IOService::stop(provider);
}

bool AMDRM::terminate(IOOptionBits options) {
    m_terminated = true;
    return IOService::terminate(options);
}

/* =========================== AMDRMUserClient ============================= */

OSDefineMetaClassAndStructors(AMDRMUserClient, IOUserClient)

bool AMDRMUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type,
                                   OSDictionary *properties) {
    m_driver = nullptr;
    m_task = owningTask;
    m_type = type;
    m_closed = false;
    m_lastBOHandle = 0;
    m_lastMemoryType = 0;
    return IOUserClient::initWithTask(owningTask, securityID, type, properties);
}

bool AMDRMUserClient::start(IOService *provider) {
    m_driver = OSDynamicCast(AMDRM, provider);
    if (!m_driver) return false;
    return IOUserClient::start(provider);
}

void AMDRMUserClient::stop(IOService *provider) {
    m_driver = nullptr;
    IOUserClient::stop(provider);
}

IOReturn AMDRMUserClient::clientClose() {
    m_closed = true;
    /* drop mappings? real would release user maps */
    return IOUserClient::clientClose();
}

/* --------------------------- clientMemoryForType ------------------------ */

IOReturn AMDRMUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                              IOMemoryDescriptor **memory) {
    if (!memory) return kIOReturnBadArgument;
    *memory = nullptr;
    if (options) *options = 0;
    if (!m_driver) return kIOReturnNotReady;

    IOMemoryDescriptor *mem = nullptr;

    if (type == kAMDRMMemoryTypeBO) {
        uint64_t handle = m_lastBOHandle;
        IOReturn r = m_driver->mapBO(handle, &mem, nullptr, nullptr);
        if (r != kIOReturnSuccess || !mem) return kIOReturnNotFound;
    } else if (type == kAMDRMMemoryTypeRing) {
        mem = m_driver->m_ring.ringMem;
    } else if (type == kAMDRMMemoryTypeGART) {
        mem = m_driver->m_gartMem;
    } else if (type == kAMDRMMemoryTypeFence) {
        mem = m_driver->m_ring.fenceMem;
    } else if (type == kAMDRMMemoryTypeMMIO) {
        /* MMIO memory map; return underlying descriptor if available. */
        mem = nullptr; /* BAR0 IOMemoryMap; not exposed as IOMemoryDescriptor here */
        return kIOReturnUnsupported;
    } else {
        /* allow type to be a BO handle */
        uint64_t handle = (uint64_t)type;
        IOReturn r = m_driver->mapBO(handle, &mem, nullptr, nullptr);
        if (r != kIOReturnSuccess || !mem) return kIOReturnNotFound;
    }

    if (!mem) return kIOReturnNotFound;
    mem->retain();
    *memory = mem;
    m_lastMemoryType = type;
    return kIOReturnSuccess;
}

/* ----------------------------- externalMethod --------------------------- */

IOReturn AMDRMUserClient::externalMethod(UInt32 selector,
                                         IOExternalMethodArguments *arguments,
                                         IOExternalMethodDispatch *dispatch,
                                         OSObject *target,
                                         void *reference) {
    (void)dispatch;
    (void)target;
    (void)reference;

    if (m_closed) return kIOReturnNotPrivileged;
    if (!m_driver) return kIOReturnNotReady;
    if (!arguments) return kIOReturnBadArgument;

    switch (selector) {
        case kAMDRMSelectorAllocBO:   return externalAllocBO(arguments);
        case kAMDRMSelectorFreeBO:    return externalFreeBO(arguments);
        case kAMDRMSelectorMapBO:     return externalMapBO(arguments);
        case kAMDRMSelectorSubmitIB:  return externalSubmitIB(arguments);
        case kAMDRMSelectorWaitFence: return externalWaitFence(arguments);
        case kAMDRMSelectorGetInfo:   return externalGetInfo(arguments);
        default: return kIOReturnUnsupported;
    }
}

/* allocBO: scalarIn[0]=size, scalarIn[1]=flags; scalarOut[0]=handle,[1]=gpuAddr,[2]=cpuAddr,[3]=size,[4]=physAddr */
IOReturn AMDRMUserClient::externalAllocBO(IOExternalMethodArguments *args) {
    if (!args) return kIOReturnBadArgument;
    if (args->scalarInputCount < 1) return kIOReturnBadArgument;
    uint64_t size = args->scalarInput[0];
    uint32_t flags = args->scalarInputCount >= 2 ? (uint32_t)args->scalarInput[1] : 0u;

    AMDRMBODesc desc;
    memset(&desc, 0, sizeof(desc));
    IOReturn r = m_driver->ucAllocBO(m_task, size, flags, &desc);
    if (r != kIOReturnSuccess) return r;

    m_lastBOHandle = desc.handle;

    if (args->scalarOutput && args->scalarOutputCount >= 1) args->scalarOutput[0] = desc.handle;
    if (args->scalarOutput && args->scalarOutputCount >= 2) args->scalarOutput[1] = desc.gpuAddr;
    if (args->scalarOutput && args->scalarOutputCount >= 3) args->scalarOutput[2] = desc.cpuAddr;
    if (args->scalarOutput && args->scalarOutputCount >= 4) args->scalarOutput[3] = desc.size;
    if (args->scalarOutput && args->scalarOutputCount >= 5) args->scalarOutput[4] = desc.physAddr;

    /* structureOutput if provided */
    if (args->structureOutput && args->structureOutputSize >= sizeof(AMDRMBODesc)) {
        memcpy(args->structureOutput, &desc, sizeof(AMDRMBODesc));
    }
    return kIOReturnSuccess;
}

/* freeBO: scalarIn[0]=handle */
IOReturn AMDRMUserClient::externalFreeBO(IOExternalMethodArguments *args) {
    if (!args) return kIOReturnBadArgument;
    if (args->scalarInputCount < 1) return kIOReturnBadArgument;
    uint64_t handle = args->scalarInput[0];
    IOReturn r = m_driver->ucFreeBO(handle);
    if (m_lastBOHandle == handle) m_lastBOHandle = 0;
    return r;
}

/* mapBO: scalarIn[0]=handle; scalarOut[0]=cpuAddr,[1]=size; memory via clientMemoryForType(kAMDRMMemoryTypeBO) */
IOReturn AMDRMUserClient::externalMapBO(IOExternalMethodArguments *args) {
    if (!args) return kIOReturnBadArgument;
    if (args->scalarInputCount < 1) return kIOReturnBadArgument;
    uint64_t handle = args->scalarInput[0];
    m_lastBOHandle = handle;

    IOMemoryDescriptor *mem = nullptr;
    uint64_t cpuAddr = 0, size = 0;
    IOReturn r = m_driver->ucMapBO(handle, &mem, &cpuAddr, &size);
    if (r != kIOReturnSuccess) return r;

    if (args->scalarOutput && args->scalarOutputCount >= 1) args->scalarOutput[0] = cpuAddr;
    if (args->scalarOutput && args->scalarOutputCount >= 2) args->scalarOutput[1] = size;
    if (args->scalarOutput && args->scalarOutputCount >= 3) args->scalarOutput[2] = handle;

    /* If caller provided structureOutput, return a descriptor-ish blob */
    if (args->structureOutput && args->structureOutputSize >= sizeof(AMDRMBODesc)) {
        AMDRMBODesc d; memset(&d, 0, sizeof(d));
        d.handle = handle; d.size = size; d.cpuAddr = cpuAddr;
        memcpy(args->structureOutput, &d, sizeof(AMDRMBODesc));
    }

    /* release our retained ref; user client mapping is via clientMemoryForType */
    if (mem) mem->release();
    return kIOReturnSuccess;
}

/* submitIB: structureInput AMDRMSubmitIB; scalarOut[0]=status */
IOReturn AMDRMUserClient::externalSubmitIB(IOExternalMethodArguments *args) {
    if (!args) return kIOReturnBadArgument;

    AMDRMSubmitIB sub;
    memset(&sub, 0, sizeof(sub));

    if (args->structureInput && args->structureInputSize >= sizeof(AMDRMSubmitIB)) {
        memcpy(&sub, args->structureInput, sizeof(AMDRMSubmitIB));
    } else if (args->scalarInputCount >= 3) {
        sub.ibGPUAddr = args->scalarInput[0];
        sub.ibSizeDWORDs = (uint32_t)args->scalarInput[1];
        sub.vmid = (uint32_t)args->scalarInput[2];
        if (args->scalarInputCount >= 5) {
            sub.fenceAddr = args->scalarInput[3];
            sub.fenceValue = (uint32_t)args->scalarInput[4];
        }
    } else {
        return kIOReturnBadArgument;
    }

    IOReturn r = m_driver->ucSubmitIB(&sub);
    if (args->scalarOutput && args->scalarOutputCount >= 1) args->scalarOutput[0] = (uint64_t)r;
    return r;
}

/* waitFence: structureInput AMDRMWaitFence; structureOutput AMDRMWaitFence; scalarOut[0]=signaled */
IOReturn AMDRMUserClient::externalWaitFence(IOExternalMethodArguments *args) {
    if (!args) return kIOReturnBadArgument;

    AMDRMWaitFence wf;
    memset(&wf, 0, sizeof(wf));

    if (args->structureInput && args->structureInputSize >= sizeof(AMDRMWaitFence)) {
        memcpy(&wf, args->structureInput, sizeof(AMDRMWaitFence));
    } else if (args->scalarInputCount >= 1) {
        wf.fenceAddr = args->scalarInput[0];
        wf.value = args->scalarInputCount >= 2 ? args->scalarInput[1] : 1;
        wf.timeoutMs = args->scalarInputCount >= 3 ? (uint32_t)args->scalarInput[2] : 1000u;
    }

    IOReturn r = m_driver->ucWaitFence(&wf);

    if (args->structureOutput && args->structureOutputSize >= sizeof(AMDRMWaitFence)) {
        memcpy(args->structureOutput, &wf, sizeof(AMDRMWaitFence));
    }
    if (args->scalarOutput && args->scalarOutputCount >= 1) args->scalarOutput[0] = wf.signaled;
    if (args->scalarOutput && args->scalarOutputCount >= 2) args->scalarOutput[1] = wf.completed;
    return r;
}

/* getInfo: structureOutput AMDRMInfo */
IOReturn AMDRMUserClient::externalGetInfo(IOExternalMethodArguments *args) {
    if (!args) return kIOReturnBadArgument;

    AMDRMInfo info;
    memset(&info, 0, sizeof(info));
    IOReturn r = m_driver->ucGetInfo(&info);
    if (r != kIOReturnSuccess) return r;

    if (args->structureOutput && args->structureOutputSize >= sizeof(AMDRMInfo)) {
        memcpy(args->structureOutput, &info, sizeof(AMDRMInfo));
    } else if (args->scalarOutput && args->scalarOutputCount >= 1) {
        /* minimal scalar fallback */
        args->scalarOutput[0] = info.vendorID;
        if (args->scalarOutputCount >= 2) args->scalarOutput[1] = info.deviceID;
    }
    return kIOReturnSuccess;
}



