#include "DeviceOutput.hpp"
#include "rechigros/audio/OutputTiming.hpp"

#if defined(_WIN32)
#include <audioclient.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <new>
#elif defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <jni.h>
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
    const bool ready = mixed == MA_SUCCESS && ma_device_get_state(device) == ma_device_state_started;
    result = render->ReleaseBuffer(frames, ready ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
    if (FAILED(result) || mixed != MA_SUCCESS) return MA_ERROR;
  }
  return MA_SUCCESS;
}
} // namespace

// Keep the device instance stable until the control thread has stopped its render loop.
struct WasapiRouteMonitor::Notification final : IMMNotificationClient {
  std::atomic<ULONG> references{1};
  std::atomic<bool> changed{false};

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
    if (!object) return E_POINTER;
    if (id == __uuidof(IUnknown) || id == __uuidof(IMMNotificationClient)) {
      *object = static_cast<IMMNotificationClient*>(this);
      AddRef();
      return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return references.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto remaining = references.fetch_sub(1) - 1;
    if (!remaining) delete this;
    return remaining;
  }
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    if (flow == eRender && role == eConsole) changed.store(true, std::memory_order_release);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

WasapiRouteMonitor::~WasapiRouteMonitor() { detach(); }

bool WasapiRouteMonitor::attach() {
  if (notification_) return true;
  IMMDeviceEnumerator* enumerator = nullptr;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
      __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator)))) return false;
  auto* notification = new (std::nothrow) Notification;
  if (!notification || FAILED(enumerator->RegisterEndpointNotificationCallback(notification))) {
    if (notification) notification->Release();
    enumerator->Release();
    return false;
  }
  notification_ = notification;
  enumerator_ = enumerator;
  return true;
}

void WasapiRouteMonitor::detach() {
  if (!enumerator_) return;
  auto* enumerator = static_cast<IMMDeviceEnumerator*>(enumerator_);
  enumerator->UnregisterEndpointNotificationCallback(notification_);
  enumerator->Release();
  notification_->Release();
  enumerator_ = nullptr;
  notification_ = nullptr;
}

bool WasapiRouteMonitor::consumeChange() noexcept {
  return notification_ && notification_->changed.exchange(false, std::memory_order_acq_rel);
}
#endif

#if defined(__ANDROID__)
AndroidOutputHint androidPrimaryOutputHint(ma_int32 routedDevice) noexcept {
  auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
  if (!env) return {};
  auto activity = static_cast<jobject>(SDL_GetAndroidActivity());
  if (!activity) return {};
  auto cls = env->GetObjectClass(activity);
  auto method = cls ? env->GetMethodID(cls, "primaryAudioOutputHint", "(I)[I") : nullptr;
  auto array = method ? static_cast<jintArray>(env->CallObjectMethod(activity, method,
      static_cast<jint>(routedDevice))) : nullptr;
  jint values[2]{};
  if (!env->ExceptionCheck() && array && env->GetArrayLength(array) == 2) {
    env->GetIntArrayRegion(array, 0, 2, values);
  }
  const bool failed = env->ExceptionCheck();
  if (failed) env->ExceptionClear();
  if (array) env->DeleteLocalRef(array);
  if (cls) env->DeleteLocalRef(cls);
  env->DeleteLocalRef(activity);
  if (failed || values[0] <= 0 || values[1] <= 0 || values[1] > values[0]) return {};
  return {static_cast<ma_uint32>(values[0]), static_cast<ma_uint32>(values[1])};
}
#endif

void configureDeviceOutput(ma_context& context) {
#if defined(_WIN32)
  if (context.backend == ma_backend_wasapi) context.callbacks.onDeviceDataLoop = renderOutput;
#else
  (void)context;
#endif
}

} // namespace rechigros::audio
