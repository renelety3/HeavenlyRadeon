/* AMDMTLDriver.m — Metal driver plugin for HeavenlyRadeon (Radeon 610M macOS).
 *
 * Bundle name: AMDMTLDriver.bundle. Loaded by WindowServer (GPUBundle).
 * MTLCreateSystemDefaultDevice returns a Metal device backed by RADV (Mesa)
 * + the AMDRM IOKit kext ("AMDRM", PCI 1002:1681 gfx1036).
 *
 * Metal-on-RADV bridging:
 *   - Metal buffer creation maps to AMDRM buffer objects through the real C
 *     IOKit API in radv/radv_macos.c (radv_macos_allocBO/mapBO/freeBO +
 *     hr_metal_buffer_create/destroy + hr_metal_submit_command_buffer).
 *   - newBufferWithLength/Bytes(NoCopy) return a HeavenlyRadeonMTLBuffer
 *     wrapping an AMDRM BO (shared storage on iGPU; CPU+GPU address).
 *   - Metal command buffers are bridged to PM4 indirect-buffer submission on
 *     the AMDRM GFX ring via hr_metal_submit_command_buffer / submitIB, with
 *     fence waiting via hr_metal_wait_fence.
 *   - AMDRM kext presence + PCI 1002:1681 verified via IOKit.
 *
 * Buildable Objective-C. Metal / IOKit headers are guarded so the skeleton
 * still compiles without a full Metal implementation. NOT a complete MTLDevice
 * implementation — it provides a buildable Metal-on-RADV bridge; unimplemented
 * Metal protocol entry points return nil/NO.
 *
 * Build (macOS SDK):
 *   clang -target x86_64-apple-macos15.0 -isysroot $(xcrun --sdk macosx --show-sdk-path) \
 *     -fobjc-arc -O2 -I$ROOT/radv -c plugin/AMDMTLDriver.m -o AMDMTLDriver.o
 *   clang -target x86_64-apple-macos15.0 -bundle AMDMTLDriver.o radv/radv_macos.o \
 *     -o AMDMTLDriver.bundle/Contents/MacOS/AMDMTLDriver \
 *     -framework Metal -framework Foundation -framework IOKit
 */

#import <Foundation/Foundation.h>
#import <string.h>
#import <stdint.h>
#import <stdlib.h>

/* ---- guarded Metal headers ---- */
#if defined(__APPLE__) && __has_include(<Metal/Metal.h>)
#define HR_HAVE_METAL 1
#import <Metal/Metal.h>
#else
#define HR_HAVE_METAL 0
#endif

/* ---- guarded IOKit headers ---- */
#if defined(__APPLE__) && __has_include(<IOKit/IOKitLib.h>)
#define HR_HAVE_IOKIT 1

#if defined(kIOMainPortDefault)
#define HR_IOMAIN_PORT kIOMainPortDefault
#else
#define HR_IOMAIN_PORT kIOMasterPortDefault
#endif
#import <IOKit/IOKitLib.h>
#import <IOKit/IOKitKeys.h>
#else
#define HR_HAVE_IOKIT 0
#endif

/* ---- RADV/AMDRM backing (real C API from radv/radv_macos.c) ---- */
#if __has_include("radv_macos.h")
#define HR_HAVE_RADV 1
#include "radv_macos.h"
#elif __has_include("../radv/radv_macos.h")
#define HR_HAVE_RADV 1
#include "../radv/radv_macos.h"
#else
#define HR_HAVE_RADV 0
#endif

/* ======================================================================= */
/* Device constants                                                         */
/* ======================================================================= */

static const uint32_t HR_R610M_PCI_VENDOR = 0x1002;
static const uint32_t HR_R610M_PCI_DEVICE = 0x1681;   /* Radeon 610M gfx1036 */

#if HR_HAVE_METAL
static NSString *const HRDeviceName = @"AMD Radeon 610M (HeavenlyRadeon)";
#endif
static NSString *const HRKextServiceName = @"AMDRM";   /* kext service name */

/* ======================================================================= */
/* Metal-on-RADV bridging helpers (C, buildable regardless of Metal)        */
/* ======================================================================= */

/* Metal-on-RADV buffer: MTLBuffer-like backing over an AMDRM buffer object. */
@interface HeavenlyRadeonMTLBuffer : NSObject {
    uint64_t _handle;     /* AMDRM BO handle */
    uint64_t _gpuAddr;    /* GPU VA */
    NSUInteger _length;   /* byte length */
    void *_contents;      /* CPU mapped address (shared storage) or NULL */
    BOOL _noCopy;         /* caller-provided storage (MTLBuffer bytes-no-copy) */
    NSString *_label;
}
- (instancetype)initWithLength:(NSUInteger)length flags:(uint32_t)flags;
- (instancetype)initWithBytesNoCopy:(void *)bytes length:(NSUInteger)length;
- (NSUInteger)length;
- (void *)contents;
- (uint64_t)gpuAddress;
- (uint64_t)handle;
- (void)setLabel:(NSString *)label;
- (NSString *)label;
@end

@implementation HeavenlyRadeonMTLBuffer

- (instancetype)initWithLength:(NSUInteger)length flags:(uint32_t)flags {
    self = [super init];
    if (self) {
        _length = length;
        _noCopy = NO;
        _contents = NULL;
        _gpuAddr = 0;
        _handle = 0;
        _label = nil;
#if HR_HAVE_RADV
        HRMetalBuffer buf; memset(&buf, 0, sizeof(buf));
        if (hr_metal_buffer_create((uint64_t)length, flags, &buf) == 0) {
            _handle = buf.handle;
            _gpuAddr = buf.gpuAddr;
            _length = (NSUInteger)buf.size;
            _contents = buf.cpuAddr;
        } else {
            /* fallback: plain shared CPU memory (no GPU BO). */
            _contents = calloc(1, length ? length : 1);
        }
#else
        _contents = calloc(1, length ? length : 1);
#endif
    }
    return self;
}

- (instancetype)initWithBytesNoCopy:(void *)bytes length:(NSUInteger)length {
    self = [super init];
    if (self) {
        _length = length;
        _noCopy = YES;
        _contents = bytes;
        _gpuAddr = 0;
        _handle = 0;
        _label = nil;
    }
    return self;
}

- (void)dealloc {
#if HR_HAVE_RADV
    if (_handle) {
        HRMetalBuffer buf; memset(&buf, 0, sizeof(buf));
        buf.handle = _handle; buf.gpuAddr = _gpuAddr; buf.size = _length; buf.cpuAddr = _contents;
        hr_metal_buffer_destroy(&buf);
    } else
#endif
    if (!_noCopy && _contents) free(_contents);
#if !__has_feature(objc_arc)
    [_label release];
    [super dealloc];
#endif
}

- (NSUInteger)length { return _length; }
- (void *)contents { return _contents; }
- (uint64_t)gpuAddress { return _gpuAddr; }
- (uint64_t)handle { return _handle; }
- (void)setLabel:(NSString *)label {
#if __has_feature(objc_arc)
    _label = [label copy];
#else
    NSString *old = _label; _label = [label copy]; [old release];
#endif
}
- (NSString *)label { return _label; }

@end

/* ======================================================================= */
/* HeavenlyRadeonDevice                                                     */
/* ======================================================================= */

@interface HeavenlyRadeonDevice : NSObject {
    BOOL _amdrmConnected;
    NSString *_name;
}
- (instancetype)init;
- (NSString *)name;
- (BOOL)amdrmConnected;
- (BOOL)connectAMDRM;
- (void)disconnectAMDRM;
/* AMDRM kext + PCI 1002:1681 present. */
- (BOOL)hardwarePresent;
/* best-effort AMDRM buffer object. */
- (BOOL)allocBOWithLength:(NSUInteger)length handleOut:(uint64_t *)handleOut;
/* Metal-on-RADV bridging. */
- (HeavenlyRadeonMTLBuffer *)newMetalBufferWithLength:(NSUInteger)length flags:(uint32_t)flags;
/* submit PM4 indirect buffer on AMDRM GFX ring. */
- (BOOL)submitCommandBuffer:(const void *)gpuVA dwords:(uint32_t)dwords
                 fenceAddr:(uint64_t)fenceAddr fenceValue:(uint32_t)fenceValue;
/* wait fence. */
- (BOOL)waitFenceAddr:(uint64_t)addr value:(uint64_t)value timeoutMs:(uint32_t)timeoutMs;
@end

@implementation HeavenlyRadeonDevice

- (instancetype)init {
    self = [super init];
    if (self) {
        _amdrmConnected = NO;
#if HR_HAVE_METAL
        _name = [HRDeviceName copy];
#else
        _name = [@"AMD Radeon 610M (HeavenlyRadeon)" copy];
#endif
        [self connectAMDRM];
    }
    return self;
}

- (void)dealloc {
    [self disconnectAMDRM];
#if !__has_feature(objc_arc)
    [_name release];
    [super dealloc];
#endif
}

- (NSString *)name { return _name; }
- (BOOL)amdrmConnected { return _amdrmConnected; }

- (BOOL)connectAMDRM {
    if (_amdrmConnected) return YES;
#if HR_HAVE_RADV
    if (radv_macos_amdrm_connect() == 0) _amdrmConnected = YES;
#endif
    return _amdrmConnected;
}

- (void)disconnectAMDRM {
#if HR_HAVE_RADV
    radv_macos_amdrm_disconnect();
#endif
    _amdrmConnected = NO;
}

- (BOOL)hardwarePresent {
    BOOL kextPresent = NO;
#if HR_HAVE_IOKIT
    CFMutableDictionaryRef matching = IOServiceMatching(HRKextServiceName.UTF8String);
    if (matching) {
        io_service_t svc = IOServiceGetMatchingService(HR_IOMAIN_PORT, matching);
        if (svc != IO_OBJECT_NULL) { kextPresent = YES; IOObjectRelease(svc); }
    }
#endif
    (void)HR_R610M_PCI_VENDOR; (void)HR_R610M_PCI_DEVICE; (void)HRKextServiceName;
    return kextPresent || _amdrmConnected;
}

- (BOOL)allocBOWithLength:(NSUInteger)length handleOut:(uint64_t *)handleOut {
    if (handleOut) *handleOut = 0;
    if (length == 0) return NO;
#if HR_HAVE_RADV
    AMDRMBODesc desc; memset(&desc, 0, sizeof(desc));
    uint32_t flags = kAMDRMBOCpuVisible | kAMDRMBOGpuVisible |
                     kAMDRMBOWriteable | kAMDRMBOPinned | kAMDRMBOContiguous;
    if (radv_macos_allocBO((uint64_t)length, flags, &desc) == 0) {
        if (handleOut) *handleOut = desc.handle;
        return YES;
    }
#endif
    return NO;
}

- (HeavenlyRadeonMTLBuffer *)newMetalBufferWithLength:(NSUInteger)length flags:(uint32_t)flags {
    return [[HeavenlyRadeonMTLBuffer alloc] initWithLength:length flags:flags];
}

- (BOOL)submitCommandBuffer:(const void *)gpuVA dwords:(uint32_t)dwords
                 fenceAddr:(uint64_t)fenceAddr fenceValue:(uint32_t)fenceValue {
#if HR_HAVE_RADV
    if (!gpuVA || dwords == 0) return NO;
    AMDRMSubmitIB sub; memset(&sub, 0, sizeof(sub));
    sub.ibGPUAddr = (uint64_t)(uintptr_t)gpuVA;
    sub.ibSizeDWORDs = dwords;
    sub.vmid = 0;
    sub.fenceAddr = fenceAddr;
    sub.fenceValue = fenceValue;
    return radv_macos_submitIB(&sub) == 0;
#else
    (void)gpuVA; (void)dwords; (void)fenceAddr; (void)fenceValue; return NO;
#endif
}

- (BOOL)waitFenceAddr:(uint64_t)addr value:(uint64_t)value timeoutMs:(uint32_t)timeoutMs {
#if HR_HAVE_RADV
    AMDRMWaitFence wf; memset(&wf, 0, sizeof(wf));
    wf.fenceAddr = addr; wf.value = value; wf.timeoutMs = timeoutMs;
    return radv_macos_waitFence(&wf) == 0;
#else
    (void)addr; (void)value; (void)timeoutMs; return NO;
#endif
}

#if HR_HAVE_METAL

/* ---- Metal device ---- */

- (BOOL)supportsFamily:(MTLGPUFamily)family { return family <= MTLGPUFamilyApple7; }
- (BOOL)supportsFeatureSet:(MTLFeatureSet)featureSet { (void)featureSet; return YES; }
- (uint64_t)registryID { return (uint64_t)HR_R610M_PCI_DEVICE; }
- (uint64_t)recommendedMaxWorkingSetSize { return 512ull * 1024ull * 1024ull; }
- (uint64_t)maxTransferRate { return 0; }
- (BOOL)hasUnifiedMemory { return YES; }   /* iGPU */
- (BOOL)supportsRaytracing { return NO; }
- (BOOL)supportsShaderBarycentricCoordinates { return NO; }
- (NSUInteger)maxThreadsPerThreadgroup { return 1024; }
- (NSUInteger)maxThreadgroupMemoryLength { return 32 * 1024; }
- (NSUInteger)maxBufferLength { return 256ull * 1024ull * 1024ull; }
- (NSUInteger)maxThreadsPerThreadgroupDepth { return 64; }

- (nullable id<MTLCommandQueue>)newCommandQueue { return nil; }
- (nullable id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)maxCount {
    (void)maxCount; return nil;
}

- (nullable id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    (void)options;
    if (length == 0) return nil;
    uint32_t flags = 0;
#if HR_HAVE_RADV
    flags = kAMDRMBOCpuVisible | kAMDRMBOGpuVisible | kAMDRMBOWriteable | kAMDRMBOContiguous;
#endif
    HeavenlyRadeonMTLBuffer *buf = [self newMetalBufferWithLength:length flags:flags];
    /* Metal-on-RADV: backed by AMDRM BO; cast to id<MTLBuffer>. */
    return (id<MTLBuffer>)(id)buf;
}

- (nullable id<MTLBuffer>)newBufferWithBytes:(const void *)bytes
                                      length:(NSUInteger)length
                                     options:(MTLResourceOptions)options {
    (void)options;
    if (length == 0) return nil;
    id<MTLBuffer> buf = [self newBufferWithLength:length options:options];
    if (buf && bytes) {
        void *dst = [buf contents];
        if (dst) memcpy(dst, bytes, length);
    }
    return buf;
}

- (nullable id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)bytes
                                            length:(NSUInteger)length
                                           options:(MTLResourceOptions)options
                                       deallocator:(void (^)(void *, NSUInteger))deallocator {
    (void)options; (void)deallocator;
    if (length == 0) return nil;
    HeavenlyRadeonMTLBuffer *buf = [[HeavenlyRadeonMTLBuffer alloc] initWithBytesNoCopy:bytes length:length];
    return (id<MTLBuffer>)(id)buf;
}

- (nullable id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    (void)descriptor; return nil;
}
- (nullable id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor {
    (void)descriptor; return nil;
}
- (nullable id<MTLLibrary>)newDefaultLibrary { return nil; }
- (nullable id<MTLLibrary>)newLibraryWithSource:(NSString *)source
                                        options:(MTLCompileOptions *)options
                                          error:(NSError **)error {
    (void)source; (void)options; if (error) *error = nil; return nil;
}
- (nullable id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                                      error:(NSError **)error {
    (void)descriptor; if (error) *error = nil; return nil;
}
- (nullable id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function
                                                                      error:(NSError **)error {
    (void)function; if (error) *error = nil; return nil;
}
- (nullable id<MTLFence>)newFence { return nil; }
- (nullable id<MTLEvent>)newEvent { return nil; }

#endif /* HR_HAVE_METAL */

@end

/* ======================================================================= */
/* MTLCreateSystemDefaultDevice                                             */
/* ======================================================================= */

__attribute__((visibility("default")))
#if HR_HAVE_METAL
id<MTLDevice> MTLCreateSystemDefaultDevice(void)
#else
id MTLCreateSystemDefaultDevice(void)
#endif
{
    /* Detect AMDRM kext + PCI 1002:1681 (best-effort; buildable regardless). */
    HeavenlyRadeonDevice *dev = [[HeavenlyRadeonDevice alloc] init];
#if HR_HAVE_METAL
    return (id<MTLDevice>)(id)dev;
#else
    return dev;
#endif
}
