#pragma once

#include <cstdint>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace rechigros::platform {
#if defined(__APPLE__) && TARGET_OS_IPHONE
std::uint32_t beginIosInteractionObservation();
void endIosInteractionObservation();
bool takeUnqueuedIosInteractionReset();
bool takeIosAudioReset();
#else
inline std::uint32_t beginIosInteractionObservation() { return 0; }
inline void endIosInteractionObservation() {}
inline bool takeUnqueuedIosInteractionReset() { return false; }
inline bool takeIosAudioReset() { return false; }
#endif
} // namespace rechigros::platform
