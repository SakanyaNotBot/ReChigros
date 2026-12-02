# GNU C framework sources are isolated from the application's C++ headers. MSVC hosts
# compile these translation units with clang's MSVC ABI and archive the resulting COFF objects.
set(OMVC_ROOT "${PROJECT_SOURCE_DIR}/third_party/objectivelymvc")
set(OMVC_CONFIG_DIR "${CMAKE_BINARY_DIR}/omvc-include")
file(MAKE_DIRECTORY "${OMVC_CONFIG_DIR}")
if(MSVC)
  set(OMVC_POSIX_HEADERS "#define HAVE_UNISTD_H 0\n#define HAVE_SYS_TIME_H 0\n")
else()
  set(OMVC_POSIX_HEADERS "#define HAVE_UNISTD_H 1\n#define HAVE_SYS_TIME_H 1\n")
endif()
configure_file("${CMAKE_CURRENT_LIST_DIR}/OmvcConfig.h.in" "${OMVC_CONFIG_DIR}/Config.h" @ONLY)
set(OMVC_INCLUDES "${OMVC_CONFIG_DIR}"
  "${OMVC_ROOT}/objectively-src" "${OMVC_ROOT}/objectivelygpu-src" "${OMVC_ROOT}/objectivelymvc-src")
set(OMVC_PUBLIC_INCLUDES ${OMVC_INCLUDES})
set(OMVC_DEP_INCLUDES
  "${RECHIGROS_SDL_SOURCE}/include" "${SDL3_SOURCE_DIR}/include" "${sdl3_SOURCE_DIR}/include"
  "${CMAKE_BINARY_DIR}/third_party/SDL3/include-revision"
  "${CMAKE_BINARY_DIR}/third_party/SDL3/include"
  "${RECHIGROS_DOWNLOAD_DIR}/sdl3_ttf/SDL3_ttf-3.2.2/include"
  "${RECHIGROS_DOWNLOAD_DIR}/sdl3_image/SDL3_image-3.4.8/include")
foreach(dependency SDL3::Headers SDL3_ttf::SDL3_ttf SDL3_image::SDL3_image)
  if(TARGET ${dependency})
    get_target_property(includes ${dependency} INTERFACE_INCLUDE_DIRECTORIES)
    if(includes)
      foreach(include IN LISTS includes)
        if(IS_DIRECTORY "${include}")
          list(APPEND OMVC_DEP_INCLUDES "${include}")
        endif()
      endforeach()
    endif()
  endif()
endforeach()
list(REMOVE_DUPLICATES OMVC_DEP_INCLUDES)

if(MSVC)
  if(NOT RECHIGROS_GNU_C_COMPILER)
    find_program(OMVC_CLANG NAMES clang.exe clang
      HINTS "$ENV{LLVM_ROOT}/bin" "C:/Program Files/LLVM/bin"
        "$ENV{ANDROID_SDK_ROOT}/ndk/27.0.12077973/toolchains/llvm/prebuilt/windows-x86_64/bin")
    if(OMVC_CLANG)
      set(RECHIGROS_GNU_C_COMPILER "${OMVC_CLANG}" CACHE FILEPATH "GNU C compiler" FORCE)
    endif()
  endif()
  if(NOT EXISTS "${RECHIGROS_GNU_C_COMPILER}")
    message(FATAL_ERROR "ObjectivelyMVC requires clang for GNU C. Set RECHIGROS_GNU_C_COMPILER; the Android NDK clang can target the MSVC ABI.")
  endif()
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(OMVC_WINDOWS_ARCH x64)
    set(OMVC_WINDOWS_TRIPLE x86_64-pc-windows-msvc)
  else()
    set(OMVC_WINDOWS_ARCH x86)
    set(OMVC_WINDOWS_TRIPLE i686-pc-windows-msvc)
  endif()
  # The official source package carries its Windows shims, GNU regex sources and static
  # pthread/iconv dependencies. They remain in the verified download cache, not the repository.
  rechigros_download("objectively-windows/Objectively-2.4.1.tar.gz"
    "https://codeload.github.com/jdolan/Objectively/tar.gz/refs/tags/v2.4.1"
    "EAE6C3382A11DE51C883357AC866DB21493AC61FA4A7C6A1840E12EFBF504EEE")
  set(OMVC_WINDOWS_ROOT "${RECHIGROS_DOWNLOAD_DIR}/objectively-windows/Objectively-2.4.1/Objectively.vs15")
  if(NOT EXISTS "${OMVC_WINDOWS_ROOT}/Sources/Windowly.c")
    file(ARCHIVE_EXTRACT INPUT "${RECHIGROS_DOWNLOAD_DIR}/objectively-windows/Objectively-2.4.1.tar.gz"
      DESTINATION "${RECHIGROS_DOWNLOAD_DIR}/objectively-windows")
  endif()
  rechigros_download("windows-dl/dlfcn.c"
    "https://raw.githubusercontent.com/dlfcn-win32/dlfcn-win32/v1.4.2/src/dlfcn.c"
    "0B7A7E71D4BEEEF7DF6AD9422DA7B311BB15EDD05AC7016D2D93FA8F90A4944E")
  rechigros_download("windows-dl/dlfcn.h"
    "https://raw.githubusercontent.com/dlfcn-win32/dlfcn-win32/v1.4.2/src/dlfcn.h"
    "11AE64EE5746AF8EB1872C292222F865D0CA25FFF33868AACD6B5629C2C2B766")
  add_library(rechigros_windows_dl STATIC "${RECHIGROS_DOWNLOAD_DIR}/windows-dl/dlfcn.c")
  target_include_directories(rechigros_windows_dl PUBLIC "${RECHIGROS_DOWNLOAD_DIR}/windows-dl")
  target_compile_definitions(rechigros_windows_dl PRIVATE _CRT_SECURE_NO_WARNINGS)
  list(PREPEND OMVC_INCLUDES "${OMVC_WINDOWS_ROOT}/Sources/gnu")
  list(APPEND OMVC_INCLUDES "${OMVC_WINDOWS_ROOT}/Sources"
    "${OMVC_WINDOWS_ROOT}/libs/pthread/include" "${OMVC_WINDOWS_ROOT}/libs/iconv/include"
    "${RECHIGROS_DOWNLOAD_DIR}/windows-dl")
  set(OMVC_WINDOWS_DEFINITIONS BUILDING_OBJECTIVELY BUILDING_OBJECTIVELYGPU BUILDING_OBJECTIVELYMVC
    PTW32_STATIC_LIB HAVE_STRUCT_TIMESPEC _UNICODE UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

function(build_gnu_c_library_from_list omvc_target)
  set(sources ${ARGN})
  if(NOT MSVC)
    add_library(${omvc_target} STATIC ${sources})
    target_include_directories(${omvc_target} PUBLIC ${OMVC_PUBLIC_INCLUDES} PRIVATE ${OMVC_DEP_INCLUDES})
    target_link_libraries(${omvc_target} PRIVATE SDL3::Headers)
    target_compile_options(${omvc_target} PRIVATE -w)
    target_compile_definitions(${omvc_target} PRIVATE _GNU_SOURCE)
    set_target_properties(${omvc_target} PROPERTIES C_STANDARD 11 C_EXTENSIONS ON POSITION_INDEPENDENT_CODE ON)
    return()
  endif()

  set(include_arguments)
  foreach(include IN LISTS OMVC_INCLUDES OMVC_DEP_INCLUDES)
    list(APPEND include_arguments "-I${include}")
  endforeach()
  set(definitions)
  foreach(definition IN LISTS OMVC_WINDOWS_DEFINITIONS)
    list(APPEND definitions "-D${definition}")
  endforeach()
  file(GLOB_RECURSE headers CONFIGURE_DEPENDS "${OMVC_ROOT}/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/*.h")
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(codegen -O0 -gcodeview -fms-runtime-lib=dll_dbg)
  elseif(CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
    set(codegen -O2 -gcodeview -DNDEBUG -fms-runtime-lib=dll)
  elseif(CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
    set(codegen -Os -DNDEBUG -fms-runtime-lib=dll)
  else()
    set(codegen -O2 -DNDEBUG -fms-runtime-lib=dll)
  endif()
  set(objects)
  set(directory "${CMAKE_BINARY_DIR}/omvc-objects/${omvc_target}")
  foreach(source IN LISTS sources)
    string(MD5 stamp "${source}")
    get_filename_component(name "${source}" NAME)
    set(object "${directory}/${stamp}.obj")
    add_custom_command(OUTPUT "${object}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${directory}"
      COMMAND "${RECHIGROS_GNU_C_COMPILER}" --target=${OMVC_WINDOWS_TRIPLE}
        -c -w ${codegen} -std=gnu11 -fno-strict-aliasing
        ${definitions} ${include_arguments} "${source}" -o "${object}"
      DEPENDS "${source}" ${headers}
      COMMENT "GNU C ${name}" VERBATIM)
    list(APPEND objects "${object}")
  endforeach()
  set(archive "${directory}/${omvc_target}.lib")
  add_custom_command(OUTPUT "${archive}"
    COMMAND "${CMAKE_AR}" /nologo /OUT:${archive} ${objects}
    COMMAND_EXPAND_LISTS DEPENDS ${objects} COMMENT "Archive ${omvc_target}" VERBATIM)
  add_custom_target(${omvc_target}-objects DEPENDS "${archive}")
  add_library(${omvc_target} INTERFACE)
  add_dependencies(${omvc_target} ${omvc_target}-objects)
  target_link_libraries(${omvc_target} INTERFACE "${archive}")
  target_include_directories(${omvc_target} INTERFACE ${OMVC_PUBLIC_INCLUDES})
  target_compile_definitions(${omvc_target} INTERFACE ${OMVC_WINDOWS_DEFINITIONS})
endfunction()

file(GLOB objectively_sources CONFIGURE_DEPENDS "${OMVC_ROOT}/objectively-src/Objectively/*.c")
# The framework does not use Objectively's HTTP client; no additional network library is needed.
list(FILTER objectively_sources EXCLUDE REGEX "/(RESTClient|URLSession|URLSessionDataTask|URLSessionDownloadTask|URLSessionTask|URLSessionUploadTask)\\.c$")
if(MSVC)
  list(APPEND objectively_sources "${OMVC_WINDOWS_ROOT}/Sources/Windowly.c"
    "${OMVC_WINDOWS_ROOT}/Sources/gnu/regex.c")
endif()
file(GLOB objectivelygpu_sources CONFIGURE_DEPENDS "${OMVC_ROOT}/objectivelygpu-src/ObjectivelyGPU/*.c")
file(GLOB objectivelymvc_sources CONFIGURE_DEPENDS "${OMVC_ROOT}/objectivelymvc-src/ObjectivelyMVC/*.c")
build_gnu_c_library_from_list(objectively ${objectively_sources})
build_gnu_c_library_from_list(objectivelygpu ${objectivelygpu_sources})
build_gnu_c_library_from_list(objectivelymvc ${objectivelymvc_sources})
target_link_libraries(objectivelygpu INTERFACE ${RECHIGROS_SDL_TARGET})
target_link_libraries(objectivelymvc INTERFACE objectivelygpu SDL3_ttf::SDL3_ttf SDL3_image::SDL3_image)
if(MSVC)
  target_link_libraries(objectively INTERFACE
    "${OMVC_WINDOWS_ROOT}/libs/pthread/lib/${OMVC_WINDOWS_ARCH}/pthread.lib"
    "${OMVC_WINDOWS_ROOT}/libs/iconv/lib/${OMVC_WINDOWS_ARCH}/iconv.lib"
    rechigros_windows_dl ws2_32 legacy_stdio_definitions)
else()
  if(CMAKE_DL_LIBS)
    target_link_libraries(objectively INTERFACE ${CMAKE_DL_LIBS})
  endif()
  if(NOT ANDROID AND NOT OHOS)
    find_package(Iconv REQUIRED)
    target_link_libraries(objectively INTERFACE Iconv::Iconv)
  endif()
endif()
