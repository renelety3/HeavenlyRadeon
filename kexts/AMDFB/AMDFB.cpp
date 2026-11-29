// AMDFB — display framebuffer kext (аналог NVRMFB / KMS).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>

class AMDFB : public IOService {
    OSDeclareDefaultStructors(AMDFB)
public:
    virtual bool start(IOService *p) override { if(!super::start(p)) return false; IOLog("AMDFB: start (stub)\n"); registerService(); return true; }
    virtual void stop(IOService *p) override { IOLog("AMDFB: stop\n"); super::stop(p); }
};
OSDefineMetaClassAndStructors(AMDFB, IOService)
