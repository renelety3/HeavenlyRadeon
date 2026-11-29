#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>

class AMDRM : public IOService {
    OSDeclareDefaultStructors(AMDRM)
public:
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
};

#define AMD_VENDOR_ID 0x1002
#define AMD_DEVICE_ID_610M 0x1681
