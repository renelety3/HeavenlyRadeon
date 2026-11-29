// AMDAccel — WindowServer accelerator kext (аналог NVAccel).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>

class AMDAccel : public IOService {
    OSDeclareDefaultStructors(AMDAccel)
public:
    virtual bool start(IOService *p) override { if(!super::start(p)) return false; IOLog("AMDAccel: start (stub)\n"); registerService(); return true; }
    virtual void stop(IOService *p) override { IOLog("AMDAccel: stop\n"); super::stop(p); }
};
OSDefineMetaClassAndStructors(AMDAccel, IOService)
