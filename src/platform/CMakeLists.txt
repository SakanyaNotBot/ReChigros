add_library(rechigros_platform STATIC
  AssetManager.cpp
  Archive.cpp
  FileDialog.cpp
  FileSystem.cpp
  Gif.cpp)
if(IOS)
  # The document picker is Objective-C++ and needs the UIKit view controller SDL owns, so
  # it lives beside the shared dialog sources rather than in a generic branch.
  target_sources(rechigros_platform PRIVATE FileDialogIOS.mm MediaIOS.mm IosInteraction.mm)
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/IosInteraction.mm"
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  # The picker retains its delegate and security-scoped URL across calls; automatic
  # reference counting keeps those lifetimes correct instead of leaking one object per pick.
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/FileDialogIOS.mm"
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/MediaIOS.mm"
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  # The Xcode generator reads source options through the target's per-file build flags;
  # this setting covers generators that do not forward the source property.
  set_target_properties(rechigros_platform PROPERTIES
    XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC "YES")
  # Publishing a finished recording to the photo library.
  find_library(RECHIGROS_PHOTOS_FRAMEWORK Photos REQUIRED)
  find_library(RECHIGROS_PLATFORM_AVFOUNDATION_FRAMEWORK AVFoundation REQUIRED)
  target_link_libraries(rechigros_platform PUBLIC "${RECHIGROS_PHOTOS_FRAMEWORK}"
    "${RECHIGROS_PLATFORM_AVFOUNDATION_FRAMEWORK}")
endif()
if(OHOS)
  # The system has no file dialog exposed to native code, so the picker is driven through
  # ArkTS and this bridge is the NAPI module it talks to.
  target_sources(rechigros_platform PRIVATE HarmonyosPicker.cpp)
  target_link_libraries(rechigros_platform PUBLIC libace_napi.z.so)
endif()
target_include_directories(rechigros_platform PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(rechigros_platform PUBLIC ${RECHIGROS_SDL_TARGET} miniz)
target_compile_features(rechigros_platform PUBLIC cxx_std_20)

if(APPLE)
  # FileSystem uses iconv to normalise archive member names. Apple ships libiconv as a
  # separate stub library on both macOS and iOS.
  find_library(RECHIGROS_ICONV_LIBRARY iconv)
  if(RECHIGROS_ICONV_LIBRARY)
    target_link_libraries(rechigros_platform PUBLIC "${RECHIGROS_ICONV_LIBRARY}")
  endif()
endif()
