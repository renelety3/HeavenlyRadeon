#ifndef AMDRMUSERCLIENT_H
#define AMDRMUSERCLIENT_H

#include <IOKit/IOUserClient.h>
#include <IOKit/IOService.h>
#include <mach/mach_types.h>

class AMDRM;

class AMDRMUserClient : public IOUserClient
{
    OSDeclareDefaultStructors(AMDRMUserClient)
public:
    static AMDRMUserClient *withTask(task_t owningTask, AMDRM *provider);

    virtual bool init() override;
    virtual void free() override;
    virtual bool start(IOService *provider) override;

    virtual IOReturn clientClose() override;
    virtual IOReturn clientDied() override;

    virtual IOReturn externalMethod(uint32_t selector,
                                   IOExternalMethodArguments *args,
                                   IOExternalMethodDispatch *dispatch,
                                   OSObject *target,
                                   void *reference) override;

    virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                         IOMemoryDescriptor **memory) override;

    virtual IOReturn getTargetAndMethodForIndex(IOService **targetP,
                                                UInt64 *refCon,
                                                UInt32 index) override;

private:
    IOReturn methodOpen(IOExternalMethodArguments *args);
    IOReturn methodClose(IOExternalMethodArguments *args);
    IOReturn methodGetInfo(IOExternalMethodArguments *args);
    IOReturn methodAllocBO(IOExternalMethodArguments *args);
    IOReturn methodFreeBO(IOExternalMethodArguments *args);
    IOReturn methodMapBO(IOExternalMethodArguments *args);
    IOReturn methodSubmitIB(IOExternalMethodArguments *args);
    IOReturn methodWaitFence(IOExternalMethodArguments *args);
    IOReturn methodGemOp(IOExternalMethodArguments *args);

    task_t   fTask;
    AMDRM    *fProvider;
    bool     fConnected;
    struct { uint32_t reserved; } fState;

    static IOExternalMethodDispatch sMethods[9];
};

#define kAMDRMUserClientNumMethods 9

#endif /* AMDRMUSERCLIENT_H */
