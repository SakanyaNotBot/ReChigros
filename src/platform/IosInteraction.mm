#include "rechigros/platform/IosInteraction.hpp"

#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>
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

void beginIosInteractionObservation() {
  endIosInteractionObservation();
  const auto current = generation.load();
  observer = [[NSNotificationCenter defaultCenter]
      addObserverForName:UIAccessibilityGuidedAccessStatusDidChangeNotification
      object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification*) {
        if (generation.load() != current) return;
        resetPending.store(true);
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "[ios-input] GuidedAccess=%d applicationState=%ld",
            UIAccessibilityIsGuidedAccessEnabled(),
            static_cast<long>([UIApplication sharedApplication].applicationState));
      }];
  audioObserver = [[NSNotificationCenter defaultCenter]
      addObserverForName:AVAudioSessionMediaServicesWereResetNotification
      object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification*) {
        if (generation.load() == current) audioResetPending.store(true);
      }];
}

bool takeIosAudioReset() { return audioResetPending.exchange(false); }

bool takeIosInteractionReset() { return resetPending.exchange(false); }
} // namespace rechigros::platform
