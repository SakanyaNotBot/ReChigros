build_gnu_c_library_from_list(rechigros_mvc_host
  "${CMAKE_CURRENT_SOURCE_DIR}/MvcHost.c" "${CMAKE_CURRENT_SOURCE_DIR}/TextField.c")
target_link_libraries(rechigros_mvc_host INTERFACE objectivelymvc objectivelygpu objectively)
if(NOT MSVC)
  target_compile_options(rechigros_mvc_host PRIVATE -g)
endif()

add_library(rechigros_mvc STATIC GlBackend.cpp)
target_include_directories(rechigros_mvc PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/include")
target_compile_features(rechigros_mvc PUBLIC cxx_std_20)
target_link_libraries(rechigros_mvc PUBLIC
  rechigros_mvc_host ${RECHIGROS_SDL_TARGET})
if(NOT ANDROID AND NOT IOS AND NOT OHOS)
  target_link_libraries(rechigros_mvc PUBLIC glad_gl_core_33)
endif()
if(ANDROID OR IOS OR OHOS)
  target_compile_definitions(rechigros_mvc PUBLIC RECHIGROS_GLES=1)
endif()
