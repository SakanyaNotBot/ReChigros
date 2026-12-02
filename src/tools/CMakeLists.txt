# Standalone diagnostics for the renderer. These are developer tools, not part of the
# application, and they need a desktop GL context, so the platform packages skip them.
add_executable(rechigros_block_probe block_probe.cpp)
target_include_directories(rechigros_block_probe PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(rechigros_block_probe PRIVATE
  rechigros_render rechigros_core rechigros_platform ${RECHIGROS_SDL_TARGET})
if(TARGET SDL3::SDL3main)
  target_link_libraries(rechigros_block_probe PRIVATE SDL3::SDL3main)
endif()

add_executable(rechigros_rpe_noise_probe rpe_noise_probe.cpp)
target_include_directories(rechigros_rpe_noise_probe PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(rechigros_rpe_noise_probe PRIVATE
  rechigros_render rechigros_chart rechigros_core rechigros_platform ${RECHIGROS_SDL_TARGET})
if(TARGET SDL3::SDL3main)
  target_link_libraries(rechigros_rpe_noise_probe PRIVATE SDL3::SDL3main)
endif()

# Frame-time profile: drives a chart through the real renderer and reports the per-frame
# distribution, so performance work has a repeatable before/after gate.
add_executable(rechigros_frame_profile frame_profile.cpp)
add_executable(rechigros_session_probe session_probe.cpp)
target_include_directories(rechigros_session_probe PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(rechigros_session_probe PRIVATE rechigros_core)
target_include_directories(rechigros_frame_profile PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(rechigros_frame_profile PRIVATE
  rechigros_render rechigros_chart rechigros_core rechigros_platform ${RECHIGROS_SDL_TARGET})
if(TARGET SDL3::SDL3main)
  target_link_libraries(rechigros_frame_profile PRIVATE SDL3::SDL3main)
endif()

# Blocked-combo mask probe: builds the failed-challenge readout mask on the CPU and reports
# its cell coverage, so a mask that silently fails to build cannot hide behind a screenshot.
add_executable(rechigros_blocked_combo_probe blocked_combo_probe.cpp)
target_include_directories(rechigros_blocked_combo_probe PRIVATE "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(rechigros_blocked_combo_probe PRIVATE
  rechigros_render rechigros_core rechigros_platform ${RECHIGROS_SDL_TARGET})
if(TARGET SDL3::SDL3main)
  target_link_libraries(rechigros_blocked_combo_probe PRIVATE SDL3::SDL3main)
endif()

# Framework probes use the same GNU C front end as the framework on an MSVC host.
function(rechigros_add_mvc_probe target)
  if(MSVC)
    build_gnu_c_library_from_list(${target}_code ${ARGN})
    add_executable(${target} gnu_tool_entry.cpp)
    target_link_libraries(${target} PRIVATE ${target}_code)
  else()
    add_executable(${target} ${ARGN})
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
  endif()
  target_link_libraries(${target} PRIVATE
    objectivelymvc objectivelygpu objectively ${RECHIGROS_SDL_TARGET})
endfunction()
if(TARGET objectivelymvc)
  rechigros_add_mvc_probe(rechigros_omvc_smoke "${CMAKE_CURRENT_SOURCE_DIR}/omvc_smoke.c")
  rechigros_add_mvc_probe(rechigros_omvc_settings_probe
    "${CMAKE_CURRENT_SOURCE_DIR}/omvc_settings_probe.c" "${PROJECT_SOURCE_DIR}/src/app/MvcSettings.c")
endif()

# MVC compositing into the same GL context used by gameplay, including real controls and text.
if(TARGET rechigros_mvc)
  add_executable(rechigros_mvc_gl_probe mvc_gl_probe.cpp)
  target_link_libraries(rechigros_mvc_gl_probe PRIVATE rechigros_mvc)
endif()

# Recording encoder check: pushes synthetic frames through the video encoder and verifies a
# playable file comes out, so the encode path is gated independently of the renderer.
# The encoder has two back ends behind one interface, so the bridge is part of this target too.
add_executable(rechigros_record_check record_check.cpp ../app/VideoEncoder.cpp
  ../app/VideoEncoderPlatform.cpp)
target_include_directories(rechigros_record_check PRIVATE "${PROJECT_SOURCE_DIR}/include"
  "${PROJECT_SOURCE_DIR}/src/app")
target_link_libraries(rechigros_record_check PRIVATE
  rechigros_platform ${RECHIGROS_SDL_TARGET})
if(TARGET SDL3::SDL3main)
  target_link_libraries(rechigros_record_check PRIVATE SDL3::SDL3main)
endif()