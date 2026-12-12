#include "rechigros/app/TouchInput.hpp"
#include "rechigros/app/AppContext.hpp"
#include "rechigros/app/Screens.hpp"
#include "rechigros/app/Ui.hpp"

#include <SDL3/SDL.h>

#include <memory>

namespace rechigros::app {

bool processInteractionEvent(AppContext& context, const SDL_Event& event, std::uint32_t resetType) {
  if (resetType != 0 && event.type == resetType) {
    ui::cancelInput();
    if (context.screen == Screen::Game) gameCancelTouches(context);
    return true;
  }
  return ui::processEvent(event);
}

void dispatchGameTouch(AppContext& context, const SDL_Event& event, float width, float height) {
  if (context.screen != Screen::Game) return;
  const auto id = static_cast<std::int64_t>(event.tfinger.fingerID);
  const float x = event.tfinger.x * width, y = event.tfinger.y * height;
  switch (event.type) {
    case SDL_EVENT_FINGER_DOWN:
      gamePointerDown(context, id, x, y);
      for (auto& pointer : context.heldPointers) {
        if (pointer.id == id) {
          pointer.touch = TouchContact{event.tfinger.touchID, event.tfinger.fingerID};
          pointer.missing = false;
          break;
        }
      }
      break;
    case SDL_EVENT_FINGER_MOTION: gamePointerMove(context, id, x, y); break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: gamePointerUp(context, id); break;
    default: break;
  }
}

TouchSnapshot captureTouchSnapshot() {
  TouchSnapshot snapshot;
  int count = 0;
  std::unique_ptr<SDL_TouchID, decltype(&SDL_free)> devices(SDL_GetTouchDevices(&count), SDL_free);
  if (!devices) return snapshot;
  for (int index = 0; index < count; ++index) {
    int fingersCount = 0;
    std::unique_ptr<SDL_Finger*, decltype(&SDL_free)> fingers(
        SDL_GetTouchFingers(devices.get()[index], &fingersCount), SDL_free);
    if (!fingers) return snapshot;
    for (int finger = 0; finger < fingersCount; ++finger) {
      if (fingers.get()[finger]) {
        snapshot.live.push_back({devices.get()[index], fingers.get()[finger]->id});
      }
    }
  }
  // PEEKEVENT does not consume or reorder events, including events after SDL's
  // polling sentinel. A state-table removal alone is not an input cancellation.
  for (const auto type : {SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_UP, SDL_EVENT_FINGER_CANCELED}) {
    const int pending = SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, type, type);
    if (pending < 0) return snapshot;
    if (pending == 0) continue;
    std::vector<SDL_Event> events(static_cast<std::size_t>(pending));
    const int received = SDL_PeepEvents(events.data(), pending, SDL_PEEKEVENT, type, type);
    if (received < 0) return snapshot;
    for (int index = 0; index < received; ++index) {
      const auto& event = events[static_cast<std::size_t>(index)].tfinger;
      snapshot.pending.push_back({event.touchID, event.fingerID});
    }
  }
  snapshot.valid = true;
  return snapshot;
}

} // namespace rechigros::app
