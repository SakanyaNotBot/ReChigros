#include "rechigros/platform/IosInteraction.hpp"

#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_log.h>
#include <atomic>

namespace rechigros::platform {
namespace {
id observer, audioObserver;
std::atomic<bool> resetPending{false}, audioResetPending{false};
std::atomic<unsigned> generation{0};
}

void endIosInteractionObservation() {
  generation.fetch_add(1);
  if (observer != nil) {
    [[NSNotificationCenter defaultCenter] removeObserver:observer];
    observer = nil;
  }
  if (audioObserver != nil) {
    [[NSNotificationCenter defaultCenter] removeObserver:audioObserver];
    audioObserver = nil;
  }
  resetPending.store(false);
  audioResetPending.store(false);
}

std::uint32_t beginIosInteractionObservation() {
  endIosInteractionObservation();
  const auto current = generation.load();
  const Uint32 resetType = SDL_RegisterEvents(1);
  observer = [[NSNotificationCenter defaultCenter]
      addObserverForName:UIAccessibilityGuidedAccessStatusDidChangeNotification
      object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification*) {
        if (generation.load() != current) return;
        // Keep the cancellation between the touches delivered before and after the change.
        SDL_Event event{};
        event.type = resetType;
        if (resetType == 0 || !SDL_PushEvent(&event)) resetPending.store(true);
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "[ios-input] GuidedAccess=%d applicationState=%ld",
            UIAccessibilityIsGuidedAccessEnabled(),
            static_cast<long>([UIApplication sharedApplication].applicationState));
      }];
  audioObserver = [[NSNotificationCenter defaultCenter]
      addObserverForName:AVAudioSessionMediaServicesWereResetNotification
      object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification*) {
        if (generation.load() == current) audioResetPending.store(true);
      }];
  return resetType;
}

bool takeIosAudioReset() { return audioResetPending.exchange(false); }

bool takeUnqueuedIosInteractionReset() { return resetPending.exchange(false); }
} // namespace rechigros::platform
