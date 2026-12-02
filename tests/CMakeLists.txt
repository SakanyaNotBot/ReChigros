# Shared test helpers.
set(RECHIGROS_TEST_SUPPORT "${CMAKE_CURRENT_SOURCE_DIR}")

if(TARGET rechigros_import_check AND NOT ANDROID AND NOT IOS)
  add_test(NAME rechigros_import_check COMMAND rechigros_import_check
    "${CMAKE_CURRENT_BINARY_DIR}/test-scratch/import-flow")
endif()

add_executable(rechigros_core_tests CoreTests.cpp)
# CoreTests also exercises the PEC parser, so it needs the chart layer when available.
if(TARGET rechigros_chart)
  target_link_libraries(rechigros_core_tests PRIVATE rechigros_core rechigros_chart)
else()
  target_link_libraries(rechigros_core_tests PRIVATE rechigros_core)
endif()
if(NOT ANDROID AND NOT IOS)
  add_test(NAME rechigros_core_tests COMMAND rechigros_core_tests)
endif()

if(TARGET rechigros_chart)
  add_executable(rechigros_chart_tests ChartParserTests.cpp)
  target_link_libraries(rechigros_chart_tests PRIVATE rechigros_chart)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_chart_tests COMMAND rechigros_chart_tests)
  endif()
  add_executable(rechigros_rpe_compatibility_tests RpeCompatibilityTests.cpp)
  target_link_libraries(rechigros_rpe_compatibility_tests PRIVATE rechigros_chart)
  add_executable(rechigros_rpe_curve_tests RpeCurveTests.cpp)
  target_link_libraries(rechigros_rpe_curve_tests PRIVATE rechigros_chart)
  add_executable(rechigros_rpe_geometry_tests RpeGeometryTests.cpp RpeGeometrySpriteStub.cpp
    ../src/render/scene/NoteBatch.cpp)
  target_link_libraries(rechigros_rpe_geometry_tests PRIVATE rechigros_chart)
  add_executable(rechigros_rpe_parser_units_tests RpeParserUnitsTests.cpp)
  target_link_libraries(rechigros_rpe_parser_units_tests PRIVATE rechigros_chart)
  add_executable(rechigros_rpe_resource_tests RpeResourceTests.cpp)
  target_link_libraries(rechigros_rpe_resource_tests PRIVATE rechigros_chart)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_rpe_compatibility_tests COMMAND rechigros_rpe_compatibility_tests)
    add_test(NAME rechigros_rpe_curve_tests COMMAND rechigros_rpe_curve_tests)
    add_test(NAME rechigros_rpe_geometry_tests COMMAND rechigros_rpe_geometry_tests)
    add_test(NAME rechigros_rpe_parser_units_tests COMMAND rechigros_rpe_parser_units_tests)
    add_test(NAME rechigros_rpe_resource_tests COMMAND rechigros_rpe_resource_tests)
  endif()
endif()

if(TARGET rechigros_platform)
  add_executable(rechigros_platform_tests PlatformTests.cpp)
  # The fixture writer compresses entries so the reader's raw-inflate path is exercised.
  target_link_libraries(rechigros_platform_tests PRIVATE rechigros_platform miniz)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_platform_tests COMMAND rechigros_platform_tests)
  endif()
endif()

if(TARGET rechigros_audio)
  add_executable(rechigros_audio_tests AudioTests.cpp)
  target_link_libraries(rechigros_audio_tests PRIVATE rechigros_audio)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_audio_tests COMMAND rechigros_audio_tests)
  endif()
endif()

# Exercise the packaged audio backend on the host with real miniaudio conversion.
if(TARGET miniaudio_headers AND NOT ANDROID AND NOT IOS AND NOT OHOS)
  find_package(Threads REQUIRED)
  add_executable(rechigros_ohaudio_tests
    ohaudio/OHAudioTests.cpp
    ohaudio/MiniaudioTestImpl.c
    ../src/audio/OHAudioBackend.cpp)
  target_include_directories(rechigros_ohaudio_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/ohaudio"
    "${PROJECT_SOURCE_DIR}/src/audio")
  target_compile_definitions(rechigros_ohaudio_tests PRIVATE
    MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_CUSTOM MA_NO_NULL)
  target_compile_features(rechigros_ohaudio_tests PRIVATE cxx_std_20)
  target_link_libraries(rechigros_ohaudio_tests PRIVATE
    miniaudio_headers Threads::Threads ${CMAKE_DL_LIBS})
  if(UNIX)
    target_link_libraries(rechigros_ohaudio_tests PRIVATE m)
  endif()
  add_test(NAME rechigros_ohaudio_tests COMMAND rechigros_ohaudio_tests)
  set_tests_properties(rechigros_ohaudio_tests PROPERTIES TIMEOUT 30)
endif()

if(TARGET rechigros_render)
  add_executable(rechigros_rpe_effect_tests RpeEffectTests.cpp RpeNoiseIntegrationTests.cpp)
  target_link_libraries(rechigros_rpe_effect_tests PRIVATE rechigros_render)
  target_compile_definitions(rechigros_rpe_effect_tests PRIVATE
    RECHIGROS_TEST_ASSET_ROOT="${PROJECT_SOURCE_DIR}/assets")
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_rpe_effect_tests COMMAND rechigros_rpe_effect_tests)
    add_test(NAME rechigros_rpe_effect_gl_tests COMMAND rechigros_rpe_effect_tests --gl)
    set_tests_properties(rechigros_rpe_effect_gl_tests PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  add_executable(rechigros_transition_tests TransitionTests.cpp)
  target_compile_definitions(rechigros_transition_tests PRIVATE
    RECHIGROS_TEST_ASSETS="${PROJECT_SOURCE_DIR}/assets")
  target_link_libraries(rechigros_transition_tests PRIVATE rechigros_render)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_transition_tests COMMAND rechigros_transition_tests)
  endif()
endif()

add_executable(rechigros_level_effect_tests LevelEffectTests.cpp)
target_link_libraries(rechigros_level_effect_tests PRIVATE rechigros_core)
if(NOT ANDROID AND NOT IOS)
  add_test(NAME rechigros_level_effect_tests COMMAND rechigros_level_effect_tests)
endif()

# Application-layer data helpers (metadata labels, settings clamping, replay storage).
# This suite compiles the few application sources that are free of interface and GPU
# dependencies, so their behaviour is covered by the normal test run.
if(TARGET rechigros_platform)
  add_executable(rechigros_app_data_tests
    AppDataTests.cpp
    ../src/app/InfoFile.cpp
    ../src/app/ChartLibrary.cpp
    ../src/app/Settings.cpp
    ../src/app/SmoothingClock.cpp
    ../src/app/Replay.cpp)
  target_include_directories(rechigros_app_data_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/src/app"
    "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(rechigros_app_data_tests PRIVATE
    rechigros_core rechigros_chart rechigros_platform nlohmann_json_headers)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_app_data_tests COMMAND rechigros_app_data_tests)
  endif()
endif()

# Resource-pack / skin material configuration: parsing, defaults and merge rules. The
# module is headless, so the same source compiles into the render library and this suite.
if(TARGET rechigros_platform)
  add_executable(rechigros_skin_tests
    SkinConfigTests.cpp
    ../src/render/skin/SkinConfig.cpp)
  target_include_directories(rechigros_skin_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(rechigros_skin_tests PRIVATE rechigros_platform rechigros_image_cache nlohmann_json_headers)
  if(NOT ANDROID AND NOT IOS)
    add_test(NAME rechigros_skin_tests COMMAND rechigros_skin_tests)
  endif()
endif()

if(TARGET rechigros_mvc AND NOT ANDROID AND NOT IOS)
  add_executable(rechigros_mvc_ui_tests MvcUiTests.cpp)
  target_link_libraries(rechigros_mvc_ui_tests PRIVATE rechigros_mvc)
  add_test(NAME rechigros_mvc_ui_tests COMMAND rechigros_mvc_ui_tests
    "${PROJECT_SOURCE_DIR}/assets/res/font.ttf")
  set_tests_properties(rechigros_mvc_ui_tests PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()

target_include_directories(rechigros_core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(rechigros_chart_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(rechigros_platform_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(rechigros_audio_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(rechigros_transition_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(rechigros_level_effect_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")