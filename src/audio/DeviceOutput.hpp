#pragma once

#include <miniaudio.h>

namespace rechigros::audio {

void configureDeviceOutput(ma_context& context);

#if defined(_WIN32)
class WasapiRouteMonitor final {
public:
  WasapiRouteMonitor() = default;
  ~WasapiRouteMonitor();
  WasapiRouteMonitor(const WasapiRouteMonitor&) = delete;
  WasapiRouteMonitor& operator=(const WasapiRouteMonitor&) = delete;

  bool attach();
  void detach();
  [[nodiscard]] bool consumeChange() noexcept;

private:
  struct Notification;
  Notification* notification_{};
  void* enumerator_{};
};
#endif

#if defined(__ANDROID__)
struct AndroidOutputHint { ma_uint32 sampleRate{}, periodFrames{}; };
[[nodiscard]] AndroidOutputHint androidPrimaryOutputHint(ma_int32 routedDevice = 0) noexcept;
#endif

} // namespace rechigros::audio
