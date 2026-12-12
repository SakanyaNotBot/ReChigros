#pragma once

#include <miniaudio.h>

namespace rechigros::audio::detail {

struct OHAudioState;

// miniaudio initializes only its base; native stream ownership lives alongside it.
struct OHAudioDevice {
  ma_device device{};
  OHAudioState* state{};
};

ma_result initializeOHAudioBackend(ma_context* context, const ma_context_config* config,
    ma_backend_callbacks* callbacks);

// Called on the control thread while device lifetime is locked.
void dispatchOHAudioNotifications(OHAudioDevice& device);

} // namespace rechigros::audio::detail
