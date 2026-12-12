#include "HarmonyosPicker.hpp"

#include "rechigros/platform/FileSystem.hpp"

#include <SDL3/SDL.h>
#include <napi/native_api.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

namespace rechigros::platform::harmony {
namespace {

// The native module runs on the SDL main thread while ArkTS owns the UI thread, so the answer
// travels through a thread-safe function and the blocking caller pumps SDL events while it
// waits, exactly like the platform-dialog loop in the shared implementation.
std::mutex g_mutex;
napi_threadsafe_function g_picker{};
std::atomic<bool> g_pickInFlight{false};
std::atomic<bool> g_resultReady{false};
std::string g_resultPath;

void CallJs(napi_env env, napi_value callback, void* /*context*/, void* data) {
  std::unique_ptr<char[]> kind(static_cast<char*>(data));
  if (env == nullptr || callback == nullptr || kind == nullptr) return;
  napi_value undefined = nullptr;
  if (napi_get_undefined(env, &undefined) != napi_ok) return;
  napi_value argument = nullptr;
  if (napi_create_string_utf8(env, kind.get(), NAPI_AUTO_LENGTH, &argument) != napi_ok) return;
  napi_value result = nullptr;
  // The callback starts the picker and returns; the answer arrives through deliverPicked.
  (void)napi_call_function(env, undefined, callback, 1, &argument, &result);
}

napi_value InstallPicker(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1] = {nullptr};
  if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc < 1) {
    return nullptr;
  }
  napi_valuetype type = napi_undefined;
  if (napi_typeof(env, argv[0], &type) != napi_ok || type != napi_function) return nullptr;

  napi_value name = nullptr;
  if (napi_create_string_utf8(env, "ReChigrosPicker", NAPI_AUTO_LENGTH, &name) != napi_ok) {
    return nullptr;
  }
  napi_threadsafe_function previous = nullptr;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    previous = g_picker;
    g_picker = nullptr;
  }
  if (previous != nullptr) (void)napi_release_threadsafe_function(previous, napi_tsfn_release);

  napi_threadsafe_function created = nullptr;
  if (napi_create_threadsafe_function(env, argv[0], nullptr, name, 8, 1, nullptr, nullptr,
          nullptr, CallJs, &created) != napi_ok) {
    return nullptr;
  }
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    g_picker = created;
  }
  return nullptr;
}

napi_value DeliverPicked(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value argv[1] = {nullptr};
  if (napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) != napi_ok || argc < 1) {
    return nullptr;
  }
  size_t length = 0;
  if (napi_get_value_string_utf8(env, argv[0], nullptr, 0, &length) != napi_ok) return nullptr;
  std::vector<char> buffer(length + 1, '\0');
  if (napi_get_value_string_utf8(env, argv[0], buffer.data(), buffer.size(), &length) != napi_ok) {
    return nullptr;
  }
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    g_resultPath.assign(buffer.data(), length);
  }
  g_resultReady.store(true, std::memory_order_release);
  return nullptr;
}

napi_value Init(napi_env env, napi_value exports) {
  napi_property_descriptor properties[] = {
      {"installPicker", nullptr, InstallPicker, nullptr, nullptr, nullptr, napi_default,
          nullptr},
      {"deliverPicked", nullptr, DeliverPicked, nullptr, nullptr, nullptr, napi_default,
          nullptr},
  };
  if (napi_define_properties(env, exports, sizeof(properties) / sizeof(properties[0]),
          properties) != napi_ok) {
    return exports;
  }
  return exports;
}

} // namespace
} // namespace rechigros::platform::harmony

// ArkTS imports this library by its packaged name (`libmain.so`), so the module name has to
// match the file name without the lib prefix and suffix. The constructor registers it when the
// library is loaded, before any surface exists.
static napi_module g_rechigrosPickerModule = {
    1, 0, nullptr, rechigros::platform::harmony::Init, "main", nullptr,
    {nullptr, nullptr, nullptr, nullptr}};

extern "C" __attribute__((constructor)) void ReChigrosRegisterPickerModule(void) {
  napi_module_register(&g_rechigrosPickerModule);
}

namespace rechigros::platform::harmony {

bool pickerAvailable() noexcept {
  std::lock_guard<std::mutex> guard(g_mutex);
  return g_picker != nullptr;
}

std::filesystem::path pickDocument(const char* kind) {
  if (kind == nullptr || *kind == '\0') return {};
  napi_threadsafe_function picker = nullptr;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_picker == nullptr || g_pickInFlight.load(std::memory_order_acquire)) return {};
    picker = g_picker;
    g_pickInFlight.store(true, std::memory_order_release);
    g_resultReady.store(false, std::memory_order_release);
    g_resultPath.clear();
  }
  const std::size_t size = std::strlen(kind) + 1;
  char* payload = new (std::nothrow) char[size];
  if (payload == nullptr) {
    g_pickInFlight.store(false, std::memory_order_release);
    return {};
  }
  std::memcpy(payload, kind, size);
  if (napi_call_threadsafe_function(picker, payload, napi_tsfn_nonblocking) != napi_ok) {
    delete[] payload;
    g_pickInFlight.store(false, std::memory_order_release);
    return {};
  }
  // The picker is a system UI on another thread; the SDL event pump keeps the render surface
  // alive while the dialog is up. Five minutes is generous for a human browsing a folder.
  const Uint64 deadline = SDL_GetTicks() + 300000U;
  while (!g_resultReady.load(std::memory_order_acquire) && SDL_GetTicks() < deadline) {
    SDL_PumpEvents();
    SDL_Delay(1);
  }
  std::string result;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    result = std::move(g_resultPath);
    g_resultPath.clear();
  }
  g_resultReady.store(false, std::memory_order_release);
  g_pickInFlight.store(false, std::memory_order_release);
  if (result.empty()) return {};
  return pathFromUtf8(result);
}

} // namespace rechigros::platform::harmony
