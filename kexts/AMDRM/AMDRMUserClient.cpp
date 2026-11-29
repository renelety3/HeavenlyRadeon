/* AMDRMUserClient.cpp
 *
 * The AMDRMUserClient class is declared in AMDRM.h and fully implemented in
 * AMDRM.cpp (externalMethod, clientMemoryForType, OSDefineMetaClassAndStructors).
 *
 * This translation unit intentionally does NOT redefine the class or
 * OSDefineMetaClassAndStructors (that would duplicate symbols at link time).
 * It is kept as a buildable translation unit that includes the canonical
 * header so existing build scripts that compile every kexts/AMDRM/*.cpp keep
 * working. no super-call, no IOLock-Create, no extra barrier API.
 */

#include "AMDRM.h"
