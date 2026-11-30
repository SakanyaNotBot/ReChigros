#pragma once

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace rechigros::platform {
#if defined(__APPLE__) && TARGET_OS_IPHONE
void beginIosInteractionObservation();
void endIosInteractionObservation();
bool takeIosInteractionReset();
bool takeIosAudioReset();
#else
inline void beginIosInteractionObservation() {}
inline void endIosInteractionObservation() {}
inline bool takeIosInteractionReset() { return false; }
inline bool takeIosAudioReset() { return false; }
#endif
} // namespace rechigros::platform
