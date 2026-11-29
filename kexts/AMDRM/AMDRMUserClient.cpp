// Minimal AMDRMUserClient stub.
#include <IOKit/IOUserClient.h>

class AMDRMUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AMDRMUserClient)
public:
    virtual bool start(IOService *provider) override { return super::start(provider); }
    virtual IOReturn clientClose() override { return kIOReturnSuccess; }
};
OSDefineMetaClassAndStructors(AMDRMUserClient, IOUserClient)
