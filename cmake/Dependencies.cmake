include(FetchContent)

set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL "Do not update dependencies after first download")

set(RECHIGROS_SDL_SOURCE "" CACHE PATH "Optional local SDL3 source tree")
# SDL's HarmonyOS port lives on upstream main and is not part of a release tag yet, so the
# package target is pinned to a commit archive. Each archive is verified with the hash of the
# bytes GitHub serves for that commit.
set(RECHIGROS_SDL_HARMONYOS_COMMIT "3ebae2a704f945edd51e204d96a059d3946cb58e")
set(RECHIGROS_SDL_HARMONYOS_SHA256 "219a1424bba92a31e0e8b8cea62ca9b64fa00f1a4abff0397ddfef3287d528c0")
if(NOT RECHIGROS_BUILD_APP)
  # Core and chart layers only need header-only dependencies.
  set(RECHIGROS_SDL_TARGET "")
elseif(ANDROID OR OHOS)
  # SDL hands the HarmonyOS XComponent surface to the shared library named by the ArkTS
  # page (`libraryname: 'SDL3'`), and the Android activity loads it the same way, so both
  # packaged targets need libSDL3.so rather than the static archive.
  set(SDL_SHARED ON CACHE BOOL "" FORCE)
  set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  set(RECHIGROS_SDL_TARGET SDL3::SDL3)
else()
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(RECHIGROS_SDL_TARGET SDL3::SDL3-static)
endif()
set(SDL_TEST OFF CACHE BOOL "" FORCE)

if(NOT RECHIGROS_BUILD_APP)
  # Nothing to fetch.
elseif(RECHIGROS_SDL_SOURCE AND EXISTS "${RECHIGROS_SDL_SOURCE}/CMakeLists.txt")
  file(STRINGS "${RECHIGROS_SDL_SOURCE}/include/SDL3/SDL_version.h" rechigros_sdl_version_lines
    REGEX "^#define SDL_(MAJOR|MINOR|MICRO)_VERSION[ \t]+[0-9]+")
  foreach(component MAJOR MINOR MICRO)
    string(REGEX MATCH "SDL_${component}_VERSION[ \t]+([0-9]+)" matched "${rechigros_sdl_version_lines}")
    set(rechigros_sdl_${component} "${CMAKE_MATCH_1}")
  endforeach()
  set(rechigros_sdl_version "${rechigros_sdl_MAJOR}.${rechigros_sdl_MINOR}.${rechigros_sdl_MICRO}")
  if(rechigros_sdl_version VERSION_LESS "3.4.20")
    message(FATAL_ERROR "SDL ${rechigros_sdl_version} at ${RECHIGROS_SDL_SOURCE} is too old. Use SDL 3.4.20 or newer.")
  endif()
  add_subdirectory("${RECHIGROS_SDL_SOURCE}" "${CMAKE_BINARY_DIR}/third_party/SDL3")
elseif(RECHIGROS_USE_SYSTEM_SDL)
  find_package(SDL3 3.4.20 CONFIG REQUIRED)
  if(NOT ANDROID AND NOT OHOS AND TARGET SDL3::SDL3-static)
    set(RECHIGROS_SDL_TARGET SDL3::SDL3-static)
  else()
    set(RECHIGROS_SDL_TARGET SDL3::SDL3)
  endif()
else()
  if(OHOS)
    FetchContent_Declare(SDL3
      URL https://github.com/libsdl-org/SDL/archive/${RECHIGROS_SDL_HARMONYOS_COMMIT}.tar.gz
      URL_HASH SHA256=${RECHIGROS_SDL_HARMONYOS_SHA256}
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  else()
    FetchContent_Declare(SDL3
      URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz
      URL_HASH SHA256=f3bb06f55bed9557227a700af2ea62e49497ebdf58037732a731a5fb3ef8581f)
  endif()
  FetchContent_MakeAvailable(SDL3)
endif()

set(RECHIGROS_DOWNLOAD_DIR "${PROJECT_SOURCE_DIR}/third_party/cache" CACHE PATH "Shared verified dependency download cache")
function(rechigros_download relative_path url sha256)
  set(output "${RECHIGROS_DOWNLOAD_DIR}/${relative_path}")
  get_filename_component(output_dir "${output}" DIRECTORY)
  file(MAKE_DIRECTORY "${output_dir}")
  set(needs_download TRUE)
  string(TOLOWER "${sha256}" expected_hash)
  if(EXISTS "${output}")
    file(SHA256 "${output}" current_hash)
    if("${current_hash}" STREQUAL "${expected_hash}")
      set(needs_download FALSE)
    endif()
  endif()
  if(needs_download)
    file(DOWNLOAD "${url}" "${output}"
      EXPECTED_HASH "SHA256=${sha256}"
      TLS_VERIFY ON
      STATUS download_status)
    list(GET download_status 0 status_code)
    list(GET download_status 1 status_message)
    if(NOT status_code EQUAL 0)
      file(REMOVE "${output}")
      message(FATAL_ERROR "Failed to download ${url}: ${status_message}")
    endif()
  endif()
endfunction()

set(JSDELIVR "https://cdn.jsdelivr.net/gh")
rechigros_download("nlohmann/json.hpp" "${JSDELIVR}/nlohmann/json@v3.12.0/single_include/nlohmann/json.hpp" "AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63")
add_library(nlohmann_json_headers INTERFACE)
add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json_headers)
target_include_directories(nlohmann_json_headers INTERFACE "${RECHIGROS_DOWNLOAD_DIR}")

rechigros_download("miniaudio/miniaudio.h" "${JSDELIVR}/mackron/miniaudio@0.11.26/miniaudio.h" "6B376C7FBB1352BA1E0E432AB66069B335EA9405E45CB6C30B97EF0F3C9C3E0E")
add_library(miniaudio_headers INTERFACE)
target_include_directories(miniaudio_headers INTERFACE "${RECHIGROS_DOWNLOAD_DIR}/miniaudio")

# stb is pinned to the exact commit that produces the hashes below: a branch ref would let an
# upstream push change the bytes under a fixed hash and break every fresh configure.
set(STB_REF "6b5799bae8a1fe3792691ef4b72ae26434c3e799")
rechigros_download("stb/stb_image.h" "${JSDELIVR}/nothings/stb@${STB_REF}/stb_image.h" "DFC2AADDA6295F67F677587773F25E5BF8C8AD427ED0DB7C518525C91E72E020")
rechigros_download("stb/stb_image_write.h" "${JSDELIVR}/nothings/stb@${STB_REF}/stb_image_write.h" "5D89EDC8BFFD848F3E138B2A1DBEC67AADBED591894BDE16ADE7C83DC233AF9B")
add_library(stb_headers INTERFACE)
target_include_directories(stb_headers INTERFACE "${RECHIGROS_DOWNLOAD_DIR}/stb")

# WebP decoding for packs that carry a WebP payload under a .png name. Wuffs' release is a
# single C file and covers VP8/VP8L, so no platform image framework is involved.
rechigros_download("wuffs/wuffs-v0.4.c"
  "${JSDELIVR}/google/wuffs@7f70dda95c77b10c087c0908790837b5e9c15713/release/c/wuffs-v0.4.c"
  "458066457347BD6D9BC3C906AA8292BEA4488577727569DDD9436FDD89D5F04D")
add_library(wuffs_headers INTERFACE)
target_include_directories(wuffs_headers INTERFACE "${RECHIGROS_DOWNLOAD_DIR}/wuffs")

# SDL3_ttf and SDL3_image: the interface framework renders text through SDL_ttf and decodes
# its bitmap resources through SDL_image. They are built from source next to SDL3 so the
# application never depends on a system copy that may be a different SDL3 major version.
if(RECHIGROS_BUILD_APP)
  # SDL3 can come from a local source tree, a system package or FetchContent, and each of
  # those spells its targets differently. SDL_ttf/SDL_image require the canonical
  # SDL3::SDL3 and SDL3::Headers names, so they are aliased onto whatever this tree got.
  if(NOT TARGET SDL3::Headers)
    add_library(SDL3::Headers INTERFACE)
    target_link_libraries(SDL3::Headers INTERFACE ${RECHIGROS_SDL_TARGET})
  endif()
  if(NOT TARGET SDL3::SDL3)
    add_library(SDL3::SDL3 INTERFACE)
    target_link_libraries(SDL3::SDL3 INTERFACE ${RECHIGROS_SDL_TARGET})
  endif()

  # Unpacked once into the shared cache; the extract directory is the archive's own stem.
  rechigros_download("sdl3_ttf/SDL3_ttf-3.2.2.tar.gz"
    "https://github.com/libsdl-org/SDL_ttf/releases/download/release-3.2.2/SDL3_ttf-3.2.2.tar.gz"
    "63547D58D0185C833213885B635A2C0548201CC8F301E6587C0BE1A67E1E045D")
  rechigros_download("sdl3_image/SDL3_image-3.4.8.tar.gz"
    "https://github.com/libsdl-org/SDL_image/releases/download/release-3.4.8/SDL3_image-3.4.8.tar.gz"
    "E8223B424BC7541CF84FFFF5CF7E4F24EC3711C60462CB1BD6DC1D7BD7F25477")
  # Each archive is expanded only once. Extracting on every configure costs seconds and, on
  # Windows, reports the Xcode framework symlinks as warnings.
  if(NOT EXISTS "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/SDL3_ttf-3.2.2/CMakeLists.txt")
    file(ARCHIVE_EXTRACT INPUT "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/SDL3_ttf-3.2.2.tar.gz"
      DESTINATION "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf")
  endif()
  if(NOT EXISTS "${RECHIGROS_DOWNLOAD_DIR}/sdl3_image/SDL3_image-3.4.8/CMakeLists.txt")
    file(ARCHIVE_EXTRACT INPUT "${RECHIGROS_DOWNLOAD_DIR}/sdl3_image/SDL3_image-3.4.8.tar.gz"
      DESTINATION "${RECHIGROS_DOWNLOAD_DIR}/sdl3_image")
  endif()

  # SDL_ttf releases omit the FreeType submodule. A commit marker makes the cache sensitive
  # to the selected source revision instead of merely checking for an old CMakeLists.txt.
  set(rechigros_freetype_commit "e68b75d34dc591a3f8e86962af329e5f1588a7d5")
  set(rechigros_freetype_dir "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/SDL3_ttf-3.2.2/external/freetype")
  set(rechigros_freetype_marker "${rechigros_freetype_dir}/.rechigros-commit")
  set(rechigros_freetype_cached_commit "")
  if(EXISTS "${rechigros_freetype_marker}")
    file(READ "${rechigros_freetype_marker}" rechigros_freetype_cached_commit)
    string(STRIP "${rechigros_freetype_cached_commit}" rechigros_freetype_cached_commit)
  endif()
  if(NOT "${rechigros_freetype_cached_commit}" STREQUAL "${rechigros_freetype_commit}")
    set(rechigros_freetype_archive
      "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/freetype-${rechigros_freetype_commit}.tar.gz")
    rechigros_download(
      "sdl3_ttf/freetype-${rechigros_freetype_commit}.tar.gz"
      "https://github.com/libsdl-org/freetype/archive/${rechigros_freetype_commit}.tar.gz"
      "B1E0F51D73A7287DF916E6318C95BD205698850E35DB8626EF12BA361A6B7D52")
    set(rechigros_freetype_extract "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/freetype-extract-${rechigros_freetype_commit}")
    file(REMOVE_RECURSE "${rechigros_freetype_extract}")
    file(ARCHIVE_EXTRACT INPUT "${rechigros_freetype_archive}"
      DESTINATION "${rechigros_freetype_extract}")
    file(GLOB rechigros_freetype_roots LIST_DIRECTORIES true "${rechigros_freetype_extract}/*")
    list(LENGTH rechigros_freetype_roots rechigros_freetype_root_count)
    if(NOT rechigros_freetype_root_count EQUAL 1)
      message(FATAL_ERROR "The freetype archive has an unexpected layout.")
    endif()
    list(GET rechigros_freetype_roots 0 rechigros_freetype_root)
    file(REMOVE_RECURSE "${rechigros_freetype_dir}")
    file(RENAME "${rechigros_freetype_root}" "${rechigros_freetype_dir}")
    file(WRITE "${rechigros_freetype_marker}" "${rechigros_freetype_commit}\n")
    file(REMOVE_RECURSE "${rechigros_freetype_extract}")
  endif()

  # SDL_ttf/SDL_image key their target names off BUILD_SHARED_LIBS, which this project never
  # sets; without an explicit value they would look for SDL3::SDL3-shared and re-run
  # find_package against a system install.
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(SDLTTF_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(SDLIMAGE_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(SDL_TTF_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_TTF_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TTF_INSTALL OFF CACHE BOOL "" FORCE)
  set(SDL_TTF_SAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_TTF_TESTS OFF CACHE BOOL "" FORCE)
  set(SDLTTF_SAMPLES OFF CACHE BOOL "" FORCE)
  # Harfbuzz (complex text shaping) and plutosvg (colour emoji) are optional: this interface
  # draws CJK and Latin labels from one bundled face with no shaping or emoji, so both are
  # switched off rather than vendoring their sources.
  set(SDLTTF_HARFBUZZ OFF CACHE BOOL "" FORCE)
  set(SDLTTF_PLUTOSVG OFF CACHE BOOL "" FORCE)
  # Freetype is not optional for SDL_ttf. Vendoring it avoids requiring a system copy on
  # every host, which the packaged platforms cannot provide.
  set(SDLTTF_VENDORED ON CACHE BOOL "" FORCE)
  set(SDLTTF_STRICT OFF CACHE BOOL "" FORCE)
  add_subdirectory("${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/SDL3_ttf-3.2.2"
    "${CMAKE_BINARY_DIR}/third_party/SDL3_ttf")

  set(SDL_IMAGE_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_IMAGE_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_IMAGE_INSTALL OFF CACHE BOOL "" FORCE)
  set(SDL_IMAGE_SAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_IMAGE_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_IMAGE_VENDORED OFF CACHE BOOL "" FORCE)
  set(SDLIMAGE_VENDORED OFF CACHE BOOL "" FORCE)
  set(SDLIMAGE_PNG_LIBPNG OFF CACHE BOOL "" FORCE)
  set(SDLIMAGE_SAMPLES OFF CACHE BOOL "" FORCE)
  set(SDLIMAGE_TESTS OFF CACHE BOOL "" FORCE)
  add_subdirectory("${RECHIGROS_DOWNLOAD_DIR}/sdl3_image/SDL3_image-3.4.8"
    "${CMAKE_BINARY_DIR}/third_party/SDL3_image")
endif()

if(NOT ANDROID AND NOT IOS AND NOT OHOS)
  set(GLAD_BASE "${JSDELIVR}/JoeyDeVries/LearnOpenGL@a545a703f95893258d16dbe32f5ccbb6400fd213")
  rechigros_download("glad/include/glad/glad.h" "${GLAD_BASE}/includes/glad/glad.h" "83AC58D5E5C25042ED2512418F0920F2BFF74C3B9561EA8A77CA614490CF81C2")
  rechigros_download("glad/include/KHR/khrplatform.h" "${GLAD_BASE}/includes/KHR/khrplatform.h" "FE7725728DC40D46134D9838D29E3BBBC95A70E77A1182A2BE9DED6470A2378D")
  rechigros_download("glad/src/glad.c" "${GLAD_BASE}/src/glad.c" "E56BE82DB3FAC82D62626ACD47B2DD0AA0BA8ECF2C95B3EF8E3465B67A42E5DF")
  add_library(glad_gl_core_33 STATIC "${RECHIGROS_DOWNLOAD_DIR}/glad/src/glad.c")
  target_include_directories(glad_gl_core_33 PUBLIC "${RECHIGROS_DOWNLOAD_DIR}/glad/include")
endif()

# Deflate codec for the ZIP package importer. The 3.1 series ships as an amalgamated
# source/header pair, which exports the ZIP, deflate and inflate APIs used by this project.
rechigros_download("miniz/miniz-3.1.2.zip"
  "https://github.com/richgel999/miniz/releases/download/3.1.2/miniz-3.1.2.zip"
  "F0446D863F9C19926AD9483C523FDC42E42B8D4A6A431D27E09D49C79A140D9A")
set(MINIZ_DIR "${RECHIGROS_DOWNLOAD_DIR}/miniz/miniz-3.1.2")
if(NOT EXISTS "${MINIZ_DIR}/miniz.c")
  file(MAKE_DIRECTORY "${MINIZ_DIR}")
  file(ARCHIVE_EXTRACT INPUT "${RECHIGROS_DOWNLOAD_DIR}/miniz/miniz-3.1.2.zip"
    DESTINATION "${MINIZ_DIR}")
endif()

# The archive importer lives in the platform layer, which is application-only, so the
# codec is compiled only for application builds.
if(RECHIGROS_BUILD_APP)
  add_library(miniz STATIC "${MINIZ_DIR}/miniz.c")
  target_include_directories(miniz PUBLIC "${MINIZ_DIR}")
  target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
  if(MSVC)
    target_compile_options(miniz PRIVATE /wd4005)
  endif()
endif()

add_library(miniz_headers INTERFACE)
target_include_directories(miniz_headers INTERFACE "${MINIZ_DIR}")
target_compile_definitions(miniz_headers INTERFACE MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
