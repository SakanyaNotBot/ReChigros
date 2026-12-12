#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

union SDL_Event;

namespace rechigros::app {

struct AppContext;
bool processInteractionEvent(AppContext& context, const SDL_Event& event, std::uint32_t resetType);
void dispatchGameTouch(AppContext& context, const SDL_Event& event, float width, float height);

struct TouchContact {
  std::uint64_t device{}, finger{};
  bool operator==(const TouchContact&) const = default;
};

struct TouchSnapshot {
  bool valid{};
  std::vector<TouchContact> live;
  std::vector<TouchContact> pending;

  [[nodiscard]] bool contains(TouchContact contact) const noexcept {
    return std::find(live.begin(), live.end(), contact) != live.end();
  }
  [[nodiscard]] bool awaiting(TouchContact contact) const noexcept {
    return std::find(pending.begin(), pending.end(), contact) != pending.end();
  }
};

TouchSnapshot captureTouchSnapshot();

// SDL's live table can be ahead of the polled event batch. A queued release is
// left to dispatch normally; an absent contact must survive a complete batch
// before it is cancelled. A fresh DOWN can reclaim an already absent contact.
class TouchPointer final {
public:
  [[nodiscard]] bool accepts(TouchContact contact) const noexcept { return contact_ == contact; }
  [[nodiscard]] bool active() const noexcept { return contact_.has_value(); }
  [[nodiscard]] TouchContact contact() const noexcept { return contact_.value_or(TouchContact{}); }
  void begin(TouchContact contact) noexcept { contact_ = contact; missing_ = false; }
  void reset() noexcept { contact_.reset(); missing_ = false; }
  [[nodiscard]] bool lost(const TouchSnapshot& snapshot) noexcept {
    if (!contact_ || !snapshot.valid) return false;
    if (snapshot.contains(*contact_) || snapshot.awaiting(*contact_)) {
      missing_ = false;
      return false;
    }
    return std::exchange(missing_, true);
  }

private:
  std::optional<TouchContact> contact_;
  bool missing_{};
};

} // namespace rechigros::app
