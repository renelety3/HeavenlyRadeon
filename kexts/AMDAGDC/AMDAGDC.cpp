// AMDAGDC — display-policy shim kext (аналог NVRMAGDC).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>

class AMDAGDC : public IOService {
    OSDeclareDefaultStructors(AMDAGDC)
public:
    virtual bool start(IOService *p) override { if(!super::start(p)) return false; IOLog("AMDAGDC: start (stub)\n"); registerService(); return true; }
    virtual void stop(IOService *p) override { IOLog("AMDAGDC: stop\n"); super::stop(p); }
};
OSDefineMetaClassAndStructors(AMDAGDC, IOService)
