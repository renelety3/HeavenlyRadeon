// AMDMTLDriver — Metal driver plugin for HeavenlyRadeon (Radeon 610M on macOS 26).
// Загружается WindowServer как GPUBundle. Оборачивает RADV.

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>

static const uint32_t R610M_PCI_DEVICE = 0x1681;

@interface HeavenlyRadeonDevice : NSObject <MTLDevice>
@end

@implementation HeavenlyRadeonDevice
- (NSString *)name { return @"AMD Radeon 610M (HeavenlyRadeon)"; }
- (BOOL)supportsFamily:(MTLGPUFamily)family { return family <= MTLGPUFamilyApple7; }
// ... остальные MTLDevice методы — делегирование в RADV
@end

__attribute__((visibility("default")))
id<MTLDevice> MTLCreateSystemDefaultDevice(void) {
    // Поиск PCI устройства 1002:1681 через IOKit; если найдено — создаём device.
    io_iterator_t iter = IO_OBJECT_NULL;
    io_service_t svc = IO_OBJECT_NULL;
    // stub: реальный поиск через IOServiceMatching("IOPCIDevice")
    HeavenlyRadeonDevice *dev = [[HeavenlyRadeonDevice alloc] init];
    return dev;
}
