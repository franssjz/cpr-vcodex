#pragma once

#if FREEINK_DEVICE_X4PRO
#include <cstdint>
namespace ProBoot {
void begin();
void updateStaged();
void enterRecovery();
bool trial();
bool checking();
bool authorized(uint32_t sequence);
bool updatesLocked();
bool safeMode();
bool mountedEarly();
void fail(const char* reason);
void homeRendered();
void finish(bool ready);
#ifdef SIMULATOR
bool fault(const char* stage);
#endif
}  // namespace ProBoot
#endif
