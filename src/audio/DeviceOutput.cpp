#include "DeviceOutput.hpp"
#include "rechigros/audio/OutputTiming.hpp"

#if defined(_WIN32)
#include <audioclient.h>
#endif

namespace rechigros::audio {
#if defined(_WIN32)
namespace {
ma_result renderOutput(ma_device* device) {
  auto* client = static_cast<IAudioClient*>(device->wasapi.pAudioClientPlayback);
  auto* render = static_cast<IAudioRenderClient*>(device->wasapi.pRenderClient);
  if (device->type != ma_device_type_playback || !client || !render) return MA_INVALID_OPERATION;

  const auto event = static_cast<HANDLE>(device->wasapi.hEventPlayback);
  while (ma_device_get_state(device) == ma_device_state_started) {
    const auto waited = WaitForSingleObject(event, 1000);
    if (ma_device_get_state(device) != ma_device_state_started) break;
    if (waited == WAIT_TIMEOUT) continue;
    if (waited != WAIT_OBJECT_0) return MA_ERROR;

    UINT32 padding = 0;
    HRESULT result = client->GetCurrentPadding(&padding);
    if (FAILED(result)) return MA_ERROR;
    const auto frames = outputRefillFrames(device->wasapi.actualBufferSizeInFramesPlayback,
        device->wasapi.periodSizeInFramesPlayback, padding);
    if (frames == 0) continue;
    BYTE* output = nullptr;
    result = render->GetBuffer(frames, &output);
    if (FAILED(result)) return MA_ERROR;
    // Generate only after the device has room; no completed audio waits in a client queue.
    const auto mixed = ma_device_handle_backend_data_callback(device, output, nullptr, frames);
    result = render->ReleaseBuffer(frames, mixed == MA_SUCCESS ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
    if (FAILED(result) || mixed != MA_SUCCESS) return MA_ERROR;
  }
  return MA_SUCCESS;
}
} // namespace
#endif

void configureDeviceOutput(ma_context& context) {
#if defined(_WIN32)
  if (context.backend == ma_backend_wasapi) context.callbacks.onDeviceDataLoop = renderOutput;
#else
  (void)context;
#endif
}

} // namespace rechigros::audio
