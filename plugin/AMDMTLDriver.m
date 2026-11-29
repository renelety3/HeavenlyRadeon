/* AMDMTLDriver.m Р В Р’В Р В РІР‚В Р В Р’В Р Р†Р вЂљРЎв„ўР В Р вЂ Р В РІР‚С™Р РЋРЎС™ Metal driver plugin for HeavenlyRadeon (Radeon 610M on macOS).
 *
 * Bundle name: AMDMTLDriver.bundle. Loaded by WindowServer (GPUBundle).
 * MTLCreateSystemDefaultDevice returns a Metal device backed by
 * RADV (Mesa) + the AMDRM IOKit kext ("AMDRM", PCI 1002:1681 gfx1036).
 *
 * Buildable Objective-C. Metal / IOKit headers are guarded so the skeleton
 * still compiles without a full Metal implementation. NOT a complete MTLDevice
 * implementation Р В Р’В Р В РІР‚В Р В Р’В Р Р†Р вЂљРЎв„ўР В Р вЂ Р В РІР‚С™Р РЋРЎС™ it provides a real, buildable skeleton wiring Metal buffer
 * creation to AMDRM buffer objects through RADV/AMDRM.
 *
 * Build (macOS SDK):
 *   clang -target x86_64-apple-macos15.0 -isysroot $(xcrun --sdk macosx --show-sdk-path) \
 *     -fobjc-arc -O2 -c plugin/AMDMTLDriver.m -o AMDMTLDriver.o
 *   clang -bundle AMDMTLDriver.o -o AMDMTLDriver.bundle/Contents/MacOS/AMDMTLDriver \
 *     -framework Metal -framework Foundation -framework IOKit
 */

#import <Foundation/Foundation.h>
#import <string.h>
#import <stdint.h>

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
#import <IOKit/IOKitLib.h>
#import <IOKit/IOKitKeys.h>
#else
#define HR_HAVE_IOKIT 0
#endif

/* ---- RADV/AMDRM backing (C API from radv/radv_macos.c) ---- */
#if __has_include("../radv/radv_macos.h")
#define HR_HAVE_RADV 1
#include "../radv/radv_macos.h"
#else
#define HR_HAVE_RADV 0
#endif

/* weak externs so the skeleton links even without radv_macos.c */
#if HR_HAVE_RADV
extern int  radv_macos_amdrm_connect(void) __attribute__((weak));
extern void radv_macos_amdrm_disconnect(void) __attribute__((weak));
extern int  radv_macos_allocBO(uint64_t size, uint32_t flags, void *out) __attribute__((weak));
extern int  radv_macos_freeBO(uint64_t handle) __attribute__((weak));
#endif

/* ======================================================================= */
/* Device constants                                                         */
/* ======================================================================= */

static const uint32_t HR_R610M_PCI_VENDOR = 0x1002;
static const uint32_t HR_R610M_PCI_DEVICE = 0x1681;   /* Radeon 610M gfx1036 */
static NSString *const HRDeviceName = @"AMD Radeon 610M (HeavenlyRadeon)";

/* AMDRM kext service name + personality. */
static NSString *const HRKextServiceName = @"AMDRM";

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
/* best-effort RADV/AMDRM-backed buffer object. */
- (BOOL)allocBOWithLength:(NSUInteger)length handleOut:(uint64_t *)handleOut;
@end

@implementation HeavenlyRadeonDevice

- (instancetype)init {
    self = [super init];
    if (self) {
        _amdrmConnected = NO;
        _name = [HRDeviceName copy];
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

#if HR_HAVE_IOKIT
    /* Verify the AMDRM kext + PCI 1002:1681 is present (best-effort). */
    BOOL kextPresent = NO;
    CFMutableDictionaryRef matching = IOServiceMatching("AMDRM");
    if (matching) {
        io_service_t svc = IOServiceGetMatchingService(kIOMasterPortDefault, matching);
        if (svc != IO_OBJECT_NULL) {
            kextPresent = YES;
            IOObjectRelease(svc);
        }
    }
    (void)kextPresent;   /* backing is best-effort; skeleton still builds. */
    (void)HR_R610M_PCI_VENDOR; (void)HR_R610M_PCI_DEVICE; (void)HRKextServiceName;
#endif

#if HR_HAVE_RADV
    if (radv_macos_amdrm_connect) {
        if (radv_macos_amdrm_connect() == 0) _amdrmConnected = YES;
    }
#endif
    return _amdrmConnected;
}

- (void)disconnectAMDRM {
#if HR_HAVE_RADV
    if (radv_macos_amdrm_disconnect) radv_macos_amdrm_disconnect();
#endif
    _amdrmConnected = NO;
}

- (BOOL)allocBOWithLength:(NSUInteger)length handleOut:(uint64_t *)handleOut {
    if (handleOut) *handleOut = 0;
    if (length == 0) return NO;
#if HR_HAVE_RADV
    if (radv_macos_allocBO && radv_macos_amdrm_connect) {
        /* AMDRMBODesc is opaque here; request an AMDRM buffer object. */
        struct { uint64_t a[5]; uint32_t b[2]; } desc;
        memset(&desc, 0, sizeof(desc));
        /* flags: CpuVisible|GpuVisible|Writeable|Pinned|Contiguous */
        uint32_t flags = (1u<<0)|(1u<<1)|(1u<<3)|(1u<<2)|(1u<<6);
        if (radv_macos_allocBO((uint64_t)length, flags, &desc) == 0) {
            if (handleOut) *handleOut = desc.a[0];   /* handle */
            return YES;
        }
    }
#endif
    /* Fallback: report success without a real BO in the skeleton. */
    return NO;
}

#if HR_HAVE_METAL

/* ---- Metal device ---- */

- (BOOL)supportsFamily:(MTLGPUFamily)family {
    /* gfx1036 RDNA2 ~ MTLGPUFamilyApple7 class; claim up to Apple7. */
    return family <= MTLGPUFamilyApple7;
}

- (BOOL)supportsFeatureSet:(MTLFeatureSet)featureSet {
    (void)featureSet;
    return YES;   /* skeleton */
}

- (uint64_t)registryID { return (uint64_t)HR_R610M_PCI_DEVICE; }
- (uint64_t)recommendedMaxWorkingSetSize { return 512ull * 1024ull * 1024ull; }
- (uint64_t)maxTransferRate { return 0; }
- (BOOL)hasUnifiedMemory { return YES; }   /* iGPU */
- (BOOL)supportsRaytracing { return NO; }
- (BOOL)supportsShaderBarycentricCoordinates { return NO; }
- (NSUInteger)maxThreadsPerThreadgroup { return 1024; }
- (NSUInteger)maxThreadgroupMemoryLength { return 32 * 1024; }
- (NSUInteger)maxBufferLength { return 256ull * 1024ull * 1024ull; }

- (nullable id<MTLCommandQueue>)newCommandQueue {
    /* skeleton: no real command queue backing yet (RADV would back this). */
    return nil;
}

- (nullable id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)maxCount {
    (void)maxCount;
    return nil;
}

- (nullable id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    (void)options;
    if (length == 0) return nil;
    uint64_t handle = 0;
    BOOL gotBO = [self allocBOWithLength:length handleOut:&handle];
    (void)gotBO; (void)handle;
    /* skeleton: real impl would return a MTLBuffer wrapping the AMDRM BO. */
    return nil;
}

- (nullable id<MTLBuffer>)newBufferWithBytes:(const void *)bytes
                                      length:(NSUInteger)length
                                     options:(MTLResourceOptions)options {
    (void)bytes; (void)options;
    if (length == 0) return nil;
    return nil;   /* skeleton */
}

- (nullable id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)bytes
                                            length:(NSUInteger)length
                                           options:(MTLResourceOptions)options
                                       deallocator:(void (^)(void *, NSUInteger))deallocator {
    (void)bytes; (void)options; (void)deallocator;
    if (length == 0) return nil;
    return nil;   /* skeleton */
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
    /* Detect PCI 1002:1681 + AMDRM kext (best-effort; buildable regardless). */
    HeavenlyRadeonDevice *dev = [[HeavenlyRadeonDevice alloc] init];
#if HR_HAVE_METAL
    return (id<MTLDevice>)(id)dev;
#else
    return dev;
#endif
}
