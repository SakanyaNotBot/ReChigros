#pragma once

#include <miniaudio.h>
#include <cstdint>

namespace rechigros::audio {
void* createCoreAudioClock(const ma_device& device);
void detachCoreAudioClock(void* clock);
void destroyCoreAudioClock(void* clock);
void startCoreAudioClock(void* clock, std::uint64_t outputFrame);
bool readCoreAudioClock(void* clock, double& outputFrame);
double coreAudioBufferFrames(void* clock);
} // namespace rechigros::audio
