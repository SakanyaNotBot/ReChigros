// iOS media publishing keeps the sandbox recording available while Photos asks for
// add-only access and imports the video asynchronously.
#include "rechigros/platform/FileSystem.hpp"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_IPHONE
#import <Foundation/Foundation.h>
#import <Photos/Photos.h>
#import <UIKit/UIKit.h>
#include <SDL3/SDL_log.h>

@interface RechigrosVideoSaveCompletion : NSObject
- (void)video:(NSString*)path didFinishSavingWithError:(NSError*)error contextInfo:(void*)context;
@end

@implementation RechigrosVideoSaveCompletion
- (void)video:(NSString*)path didFinishSavingWithError:(NSError*)error contextInfo:(void*)context {
  (void)path;
  __attribute__((objc_precise_lifetime)) id lifetime = (__bridge_transfer id)context;
  (void)lifetime;
  if (error == nil) SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[record] saved to the photo library");
  else SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[record] photo library save failed: %s",
      error.localizedDescription.UTF8String ?: "unknown");
}
@end

namespace rechigros::platform {

void requestVideoToPhotos(const std::filesystem::path& file) {
  @autoreleasepool {
    if (file.empty()) return;
    NSString* path = [NSString stringWithUTF8String:pathToUtf8(file).c_str()];
    if (path == nil || ![[NSFileManager defaultManager] fileExistsAtPath:path]) return;
    NSURL* url = [NSURL fileURLWithPath:path];
    void (^authorized)(PHAuthorizationStatus) = ^(PHAuthorizationStatus status) {
      bool granted = status == PHAuthorizationStatusAuthorized;
      if (@available(iOS 14.0, *)) granted = granted || status == PHAuthorizationStatusLimited;
      if (!granted) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
            "[record] photo library access not granted; the video stays in its folder");
        return;
      }
      [[PHPhotoLibrary sharedPhotoLibrary] performChanges:^{
        [PHAssetChangeRequest creationRequestForAssetFromVideoAtFileURL:url];
      } completionHandler:^(BOOL saved, NSError* error) {
        if (saved) SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[record] saved to the photo library");
        else SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "[record] photo library save failed: %s",
            error.localizedDescription.UTF8String ?: "unknown");
      }];
    };
    dispatch_async(dispatch_get_main_queue(), ^{
      if (@available(iOS 14.0, *)) {
        [PHPhotoLibrary requestAuthorizationForAccessLevel:PHAccessLevelAddOnly handler:authorized];
      } else {
        // The legacy Photos authorization API requests broader access. UIKit's asynchronous
        // video-save API uses the additions purpose string without requesting library reads.
        if (!UIVideoAtPathIsCompatibleWithSavedPhotosAlbum(path)) {
          SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "[record] video stays in its Files folder");
          return;
        }
        RechigrosVideoSaveCompletion* completion = [[RechigrosVideoSaveCompletion alloc] init];
        void* context = (__bridge_retained void*)completion;
        UISaveVideoAtPathToSavedPhotosAlbum(path, completion,
            @selector(video:didFinishSavingWithError:contextInfo:), context);
      }
    });
  }
}

} // namespace rechigros::platform
#endif
