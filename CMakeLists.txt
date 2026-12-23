cmake_minimum_required(VERSION 3.20)
project(Cabinet LANGUAGES C CXX)
include(GNUInstallDirs)
include(CTest)
option(CABINET_BUILD_HOME "Build the Cabinet library/home window" ON)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependencies.lock.json" CABINET_DEPENDENCIES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dependencies.lock.json")
string(JSON CABINET_SDL_VERSION GET "${CABINET_DEPENDENCIES}" sdl3 version)
find_package(SDL3 ${CABINET_SDL_VERSION} EXACT REQUIRED CONFIG COMPONENTS SDL3-static)
message(STATUS "Cabinet SDL: ${SDL3_VERSION} (static)")
find_package(Freetype REQUIRED)
find_package(Vulkan REQUIRED)
find_package(Python3 3.12 REQUIRED COMPONENTS Interpreter)
find_package(Git QUIET)
find_program(CABINET_GLSLANG_VALIDATOR NAMES glslangValidator REQUIRED NO_CMAKE_FIND_ROOT_PATH)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  include(CheckLinkerFlag)
  check_linker_flag(CXX "LINKER:-z,pack-relative-relocs" CABINET_LINKER_PACK_RELATIVE_RELOCS)
endif()

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_target(generate_cabinet_build_version
  COMMAND "${CMAKE_COMMAND}" "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
    "-DPYTHON_EXECUTABLE=${Python3_EXECUTABLE}"
    "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/generated/build_version.cpp"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildVersion.cmake"
  BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/generated/build_version.cpp"
  VERBATIM)
add_library(cabinet_build_version STATIC "${CMAKE_CURRENT_BINARY_DIR}/generated/build_version.cpp")
add_dependencies(cabinet_build_version generate_cabinet_build_version)
target_include_directories(cabinet_build_version PUBLIC src/common)

# Convert assets only when their inputs change, rather than on every configure.
set(CABINET_FONT_FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/AtkinsonHyperlegibleNext/AtkinsonHyperlegibleNext-Regular.ttf"
  "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/Onest/Onest-Regular.ttf"
  "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/WenQuanYiMicroHei/wqy-microhei.ttf")
file(GLOB CABINET_ICON_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/*.png")
foreach(ASSET_KIND IN ITEMS FONT ICON)
  string(TOLOWER "${ASSET_KIND}" ASSET_NAME)
  set(ASSET_MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/generated/${ASSET_NAME}_inputs.cmake")
  # Track additions/removals as well as edits, without touching an unchanged list.
  file(CONFIGURE OUTPUT "${ASSET_MANIFEST}"
    CONTENT "set(CABINET_ASSET_FILES [==[${CABINET_${ASSET_KIND}_FILES}]==])\n" @ONLY)
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/${ASSET_NAME}_data.cpp"
    COMMAND "${CMAKE_COMMAND}" "-DASSET_KIND=${ASSET_KIND}"
      "-DASSET_MANIFEST=${ASSET_MANIFEST}"
      "-DASSET_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/generated/${ASSET_NAME}_data.cpp"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedAssets.cmake"
    DEPENDS ${CABINET_${ASSET_KIND}_FILES} "${ASSET_MANIFEST}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedAssets.cmake"
    COMMENT "Embedding ${ASSET_NAME} assets" VERBATIM)
endforeach()
add_library(cabinet_text STATIC
  src/common/ui_text.cpp src/common/ui_footer.cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/font_data.cpp"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/icon_data.cpp")
target_compile_features(cabinet_text PUBLIC cxx_std_20)
target_include_directories(cabinet_text PUBLIC src/common)
target_link_libraries(cabinet_text PUBLIC SDL3::SDL3-static Freetype::Freetype)
add_library(cabinet_systems STATIC src/common/system_catalog.cpp)
target_compile_features(cabinet_systems PUBLIC cxx_std_20)
target_include_directories(cabinet_systems PUBLIC src/common)
target_link_libraries(cabinet_systems PRIVATE SDL3::SDL3-static)
install(FILES assets/fonts/AtkinsonHyperlegibleNext/OFL.txt
  DESTINATION ${CMAKE_INSTALL_DATADIR}/cabinet/fonts/AtkinsonHyperlegibleNext)
install(FILES assets/fonts/Onest/OFL.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/cabinet/fonts/Onest)
install(FILES assets/fonts/WenQuanYiMicroHei/LICENSE_Apache2.txt assets/fonts/WenQuanYiMicroHei/LICENSE_GPLv3.txt
  assets/fonts/WenQuanYiMicroHei/AUTHORS.txt assets/fonts/WenQuanYiMicroHei/README.txt
  DESTINATION ${CMAKE_INSTALL_DATADIR}/cabinet/fonts/WenQuanYiMicroHei)
install(FILES third_party/SDL-LICENSE.txt third_party/film-noise-LICENSE.txt third_party/CAS-LICENSE.txt
  third_party/CRT-Geom-LICENSE.txt third_party/SMAA-LICENSE.txt
  DESTINATION ${CMAKE_INSTALL_DATADIR}/cabinet/licenses)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/cabinet/licenses RENAME GPL-3.0.txt)

set(CABINET_SHADER_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/shaders")
file(GLOB CABINET_EFFECT_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/effects/*.glsl")
set(CABINET_EFFECT_HEADERS
  "${CABINET_SHADER_OUTPUT_DIR}/effect_vertex_shaders.h"
  "${CABINET_SHADER_OUTPUT_DIR}/shader_definitions.h"
  "${CABINET_SHADER_OUTPUT_DIR}/shader_programs.h")
foreach(EFFECT_FILE IN LISTS CABINET_EFFECT_FILES)
  get_filename_component(EFFECT_NAME "${EFFECT_FILE}" NAME_WE)
  list(APPEND CABINET_EFFECT_HEADERS "${CABINET_SHADER_OUTPUT_DIR}/${EFFECT_NAME}_shaders.h")
endforeach()
set(CABINET_EFFECT_MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/generated/shader_inputs.cmake")
file(CONFIGURE OUTPUT "${CABINET_EFFECT_MANIFEST}"
  CONTENT "set(CABINET_EFFECT_FILES [==[${CABINET_EFFECT_FILES}]==])\n" @ONLY)
add_custom_command(OUTPUT ${CABINET_EFFECT_HEADERS}
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py"
    --output-dir "${CABINET_SHADER_OUTPUT_DIR}" --group effects --glslang "${CABINET_GLSLANG_VALIDATOR}"
  DEPENDS ${CABINET_EFFECT_FILES} "${CABINET_EFFECT_MANIFEST}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py" "${CABINET_GLSLANG_VALIDATOR}"
  COMMENT "Compiling configurable shaders" VERBATIM)
set(CABINET_INTERNAL_HEADERS "${CABINET_SHADER_OUTPUT_DIR}/vulkan_snapshot_shader.h")
add_custom_command(OUTPUT ${CABINET_INTERNAL_HEADERS}
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py"
    --output-dir "${CABINET_SHADER_OUTPUT_DIR}" --group internal --glslang "${CABINET_GLSLANG_VALIDATOR}"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/internal/vulkan_snapshot.comp"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py" "${CABINET_GLSLANG_VALIDATOR}"
  COMMENT "Compiling Vulkan snapshot shader" VERBATIM)
set(CABINET_SHARP_SHADER_HEADER "${CABINET_SHADER_OUTPUT_DIR}/vulkan_sharp_bilinear_shader.h")
add_custom_command(OUTPUT "${CABINET_SHARP_SHADER_HEADER}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py"
    --output-dir "${CABINET_SHADER_OUTPUT_DIR}" --group sharp --glslang "${CABINET_GLSLANG_VALIDATOR}"
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/internal/vulkan_sharp_bilinear.frag"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/internal/sharp_bilinear.glsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py" "${CABINET_GLSLANG_VALIDATOR}"
  COMMENT "Compiling Vulkan sharp bilinear shader" VERBATIM)
list(APPEND CABINET_INTERNAL_HEADERS "${CABINET_SHARP_SHADER_HEADER}")
option(CABINET_ARMADA_DRM "Support direct bottom-panel leases on Armada" OFF)
if(CABINET_ARMADA_DRM)
  set(CABINET_ARMADA_SHADER_HEADER "${CABINET_SHADER_OUTPUT_DIR}/armada_display_shaders.h")
  add_custom_command(OUTPUT "${CABINET_ARMADA_SHADER_HEADER}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py"
      --output-dir "${CABINET_SHADER_OUTPUT_DIR}" --group armada --glslang "${CABINET_GLSLANG_VALIDATOR}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/internal/armada_display.vert"
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/internal/armada_display.frag"
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/shaders/internal/sharp_bilinear.glsl"
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_shaders.py" "${CABINET_GLSLANG_VALIDATOR}"
    COMMENT "Compiling Armada display shaders" VERBATIM)
  list(APPEND CABINET_INTERNAL_HEADERS "${CABINET_ARMADA_SHADER_HEADER}")
endif()
add_custom_target(cabinet-shaders DEPENDS ${CABINET_EFFECT_HEADERS} ${CABINET_INTERNAL_HEADERS})

add_library(cabinet_runner_core STATIC
  src/runner/runner.cpp src/runner/runner_session.cpp src/runner/runner_game_files.cpp src/runner/runner_settings.cpp
  src/runner/async_audio.cpp src/runner/runahead.cpp src/runner/runner_diagnostics.cpp src/runner/runner_pacing.cpp
  src/runner/game_presentation.cpp src/runner/shader_chain.cpp src/runner/shader_gl.cpp src/runner/shader_vulkan.cpp
  src/runner/secondary_window.cpp src/runner/core_options.cpp src/runner/settings_store.cpp src/runner/input_router.cpp
  src/runner/libretro_core.cpp src/runner/audio_output.cpp src/runner/save_manager.cpp src/runner/runner_options.cpp
  src/runner/frontend.cpp src/runner/hardware_video.cpp src/runner/vulkan_video.cpp src/runner/input_bindings.cpp)
add_dependencies(cabinet_runner_core cabinet-shaders)
target_include_directories(cabinet_runner_core PUBLIC "${CABINET_SHADER_OUTPUT_DIR}")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/core-info.json" CABINET_CORE_INFO)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/core-info.json")
string(JSON CABINET_CORE_INFO_COUNT LENGTH "${CABINET_CORE_INFO}" cores)
math(EXPR CABINET_CORE_INFO_LAST "${CABINET_CORE_INFO_COUNT} - 1")
set(CABINET_DETERMINISTIC_CORES "")
foreach(INDEX RANGE ${CABINET_CORE_INFO_LAST})
  string(JSON CORE_NAME MEMBER "${CABINET_CORE_INFO}" cores ${INDEX})
  string(JSON STATE_FEATURES GET "${CABINET_CORE_INFO}" cores ${CORE_NAME} savestate_features)
  if(STATE_FEATURES STREQUAL "deterministic")
    string(APPEND CABINET_DETERMINISTIC_CORES "    \"${CORE_NAME}\",\n")
  endif()
endforeach()
configure_file(src/runner/core_metadata.h.in generated/core_metadata.h @ONLY)
target_include_directories(cabinet_runner_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_features(cabinet_runner_core PUBLIC cxx_std_20)
target_include_directories(cabinet_runner_core PUBLIC src/runner third_party/libretro)
find_package(Threads REQUIRED)
target_link_libraries(cabinet_runner_core PUBLIC SDL3::SDL3-static cabinet_text cabinet_systems Vulkan::Vulkan
  PRIVATE Threads::Threads)
if(CABINET_ARMADA_DRM)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(CABINET_DRM REQUIRED IMPORTED_TARGET libdrm wayland-client gbm egl)
  pkg_check_modules(CABINET_WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
  find_program(CABINET_WAYLAND_SCANNER wayland-scanner REQUIRED)
  pkg_get_variable(CABINET_WAYLAND_PROTOCOL_DIR wayland-protocols pkgdatadir)
  set(CABINET_LEASE_XML "${CABINET_WAYLAND_PROTOCOL_DIR}/staging/drm-lease/drm-lease-v1.xml")
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/drm-lease-client.h"
    COMMAND "${CABINET_WAYLAND_SCANNER}" client-header "${CABINET_LEASE_XML}" "${CMAKE_CURRENT_BINARY_DIR}/generated/drm-lease-client.h"
    DEPENDS "${CABINET_LEASE_XML}")
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/drm-lease-protocol.c"
    COMMAND "${CABINET_WAYLAND_SCANNER}" private-code "${CABINET_LEASE_XML}" "${CMAKE_CURRENT_BINARY_DIR}/generated/drm-lease-protocol.c"
    DEPENDS "${CABINET_LEASE_XML}")
  target_sources(cabinet_runner_core PRIVATE src/runner/armada_drm.cpp src/runner/armada_gbm.cpp src/runner/armada_vulkan.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/generated/drm-lease-client.h"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/drm-lease-protocol.c")
  target_include_directories(cabinet_runner_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_link_libraries(cabinet_runner_core PRIVATE PkgConfig::CABINET_DRM)
  target_compile_definitions(cabinet_runner_core PUBLIC CABINET_ARMADA_DRM=1)
endif()
add_executable(cabinet-runner src/runner/runner_main.cpp src/runner/runner_network.cpp src/runner/runner_filesystem.cpp)
target_link_libraries(cabinet-runner PRIVATE cabinet_runner_core cabinet_build_version)
if(CABINET_LINKER_PACK_RELATIVE_RELOCS)
  target_link_options(cabinet-runner PRIVATE "LINKER:-z,pack-relative-relocs")
endif()
install(TARGETS cabinet-runner RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(CABINET_BUILD_HOME)
  find_package(LibArchive REQUIRED)
  find_package(JPEG REQUIRED)
  find_package(PNG REQUIRED)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(JXL REQUIRED IMPORTED_TARGET libjxl>=0.11)
  find_package(CURL 7.85 REQUIRED)
  find_package(nlohmann_json REQUIRED)
  find_package(SQLite3 REQUIRED)
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
  add_library(cabinet_home STATIC
    src/home/library.cpp src/home/game_process.cpp src/home/disc_playlist.cpp src/home/file_browser.cpp
    src/home/home.cpp src/home/home_actions.cpp src/home/home_app.cpp src/home/home_editor.cpp src/home/home_input.cpp
    src/home/home_render.cpp src/home/text_edit.cpp src/home/boxart.cpp src/home/steamgriddb.cpp src/home/firmware.cpp
    src/home/rom_archive.cpp src/home/rom_cache.cpp src/home/appimage_update.cpp src/home/home_update.cpp)
  target_compile_features(cabinet_home PUBLIC cxx_std_20)
  target_include_directories(cabinet_home PUBLIC src/home PRIVATE third_party/libretro)
  if(TARGET SQLite3::SQLite3)
    set(CABINET_SQLITE_TARGET SQLite3::SQLite3)
  else()
    set(CABINET_SQLITE_TARGET SQLite::SQLite3)
  endif()
  target_link_libraries(cabinet_home PUBLIC SDL3::SDL3-static ${CABINET_SQLITE_TARGET} LibArchive::LibArchive OpenSSL::Crypto JPEG::JPEG PNG::PNG PkgConfig::JXL CURL::libcurl nlohmann_json::nlohmann_json cabinet_text cabinet_systems)
  target_link_libraries(cabinet_home PRIVATE cabinet_build_version)
  string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" CABINET_CORE_ARCH)
  if(CABINET_CORE_ARCH MATCHES "^(amd64|x86_64)$")
    set(CABINET_CORE_ARCH x86_64)
  elseif(CABINET_CORE_ARCH MATCHES "^(arm64|aarch64)$")
    set(CABINET_CORE_ARCH aarch64)
  else()
    message(FATAL_ERROR "No locked core recipes for ${CMAKE_SYSTEM_PROCESSOR}")
  endif()
  set(CABINET_LOCKED_CORES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/cores/${CABINET_CORE_ARCH}" CACHE PATH "Verified core bundle built by tools/build_cores.py")
  set(CABINET_CORE_TOOLCHAIN_ARGS)
  if(CMAKE_CROSSCOMPILING)
    if(NOT CMAKE_TOOLCHAIN_FILE)
      message(FATAL_ERROR "Core cross-builds require CMAKE_TOOLCHAIN_FILE")
    endif()
    list(APPEND CABINET_CORE_TOOLCHAIN_ARGS --toolchain "${CMAKE_TOOLCHAIN_FILE}")
  endif()
  add_custom_target(cabinet-cores
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_cores.py"
      --arch "${CABINET_CORE_ARCH}" --output "${CABINET_LOCKED_CORES_DIR}" ${CABINET_CORE_TOOLCHAIN_ARGS}
    COMMENT "Build the pinned core bundle")
  add_custom_target(verify-cabinet-cores
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_cores.py"
      --verify --arch "${CABINET_CORE_ARCH}" --output "${CABINET_LOCKED_CORES_DIR}"
    COMMENT "Verify the locked core bundle")
  configure_file(cmake/InstallCores.cmake.in generated/InstallCores.cmake @ONLY)
  target_compile_definitions(cabinet_home PRIVATE
    CABINET_LOCKED_CORES_DIR="${CABINET_LOCKED_CORES_DIR}"
    CABINET_CORE_SUFFIX="${CMAKE_SHARED_LIBRARY_SUFFIX}"
    CABINET_DATA_SUBDIR="../${CMAKE_INSTALL_DATADIR}/cabinet")
  add_executable(cabinet src/home/main.cpp)
  target_link_libraries(cabinet PRIVATE cabinet_home)
  if(CABINET_LINKER_PACK_RELATIVE_RELOCS)
    target_link_options(cabinet PRIVATE "LINKER:-z,pack-relative-relocs")
  endif()
  # Building the home target also supplies its default sibling runner.
  add_dependencies(cabinet cabinet-runner)
  install(TARGETS cabinet RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/generated/InstallCores.cmake")
  install(DIRECTORY "${CABINET_LOCKED_CORES_DIR}/" DESTINATION ${CMAKE_INSTALL_DATADIR}/cabinet/cores)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(cabinet_runner_core PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(cabinet_text PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(cabinet_systems PRIVATE -Wall -Wextra -Wpedantic)
  if(CABINET_BUILD_HOME)
    target_compile_options(cabinet PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(cabinet_home PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

if(BUILD_TESTING)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(runner_filesystem_test tests/runner_filesystem_test.cpp src/runner/runner_filesystem.cpp)
    target_include_directories(runner_filesystem_test PRIVATE src/runner)
    target_compile_features(runner_filesystem_test PRIVATE cxx_std_20)
    add_test(NAME runner_filesystem COMMAND runner_filesystem_test)
    add_executable(runner_network_test tests/runner_network_test.cpp src/runner/runner_network.cpp)
    target_include_directories(runner_network_test PRIVATE src/runner)
    target_compile_features(runner_network_test PRIVATE cxx_std_20)
    target_link_libraries(runner_network_test PRIVATE Threads::Threads)
    add_test(NAME runner_network COMMAND runner_network_test)
    set_tests_properties(runner_network PROPERTIES TIMEOUT 10)
  endif()
  add_executable(async_audio_test tests/async_audio_test.cpp)
  target_link_libraries(async_audio_test PRIVATE cabinet_runner_core)
  add_test(NAME async_audio COMMAND async_audio_test)
  set_tests_properties(async_audio PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy" TIMEOUT 15)
  add_executable(runahead_test tests/runahead_test.cpp)
  target_link_libraries(runahead_test PRIVATE cabinet_runner_core)
  add_test(NAME runahead COMMAND runahead_test)
  set_tests_properties(runahead PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 15)
  add_executable(frame_pacing_test tests/frame_pacing_test.cpp)
  target_include_directories(frame_pacing_test PRIVATE src/runner)
  target_compile_features(frame_pacing_test PRIVATE cxx_std_20)
  add_test(NAME frame_pacing COMMAND frame_pacing_test)
  add_executable(runner_pacing_test tests/runner_pacing_test.cpp)
  target_link_libraries(runner_pacing_test PRIVATE cabinet_runner_core)
  add_test(NAME runner_pacing COMMAND runner_pacing_test)
  set_tests_properties(runner_pacing PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 10)
  add_executable(save_failures_test tests/save_failures_test.cpp)
  target_link_libraries(save_failures_test PRIVATE cabinet_runner_core)
  target_link_options(save_failures_test PRIVATE "LINKER:--wrap=renameat2")
  add_test(NAME save_state_failures COMMAND save_failures_test)
  add_executable(rumble_lifecycle_test tests/rumble_lifecycle_test.cpp)
  target_link_libraries(rumble_lifecycle_test PRIVATE cabinet_runner_core Threads::Threads)
  add_test(NAME rumble_lifecycle COMMAND rumble_lifecycle_test)
  set_tests_properties(rumble_lifecycle PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 10)
  add_executable(gyro_test tests/gyro_test.cpp)
  target_link_libraries(gyro_test PRIVATE cabinet_runner_core)
  add_test(NAME gyro COMMAND gyro_test)
  set_tests_properties(gyro PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 10)
  add_library(cabinet_test_core MODULE tests/test_core.cpp)
  target_include_directories(cabinet_test_core PRIVATE third_party/libretro)
  target_compile_features(cabinet_test_core PRIVATE cxx_std_20)
  target_link_libraries(cabinet_test_core PRIVATE Threads::Threads)
  add_library(cabinet_test_path_core MODULE tests/test_core.cpp)
  target_include_directories(cabinet_test_path_core PRIVATE third_party/libretro)
  target_compile_features(cabinet_test_path_core PRIVATE cxx_std_20)
  target_compile_definitions(cabinet_test_path_core PRIVATE CABINET_TEST_FULLPATH=1)
  target_link_libraries(cabinet_test_path_core PRIVATE Threads::Threads)
  add_executable(core_lifecycle_test tests/core_lifecycle_test.cpp)
  target_link_libraries(core_lifecycle_test PRIVATE cabinet_runner_core)
  add_dependencies(core_lifecycle_test cabinet_test_core)
  add_test(NAME core_lifecycle COMMAND core_lifecycle_test "$<TARGET_FILE:cabinet_test_core>")
  add_executable(runner_integration_test tests/runner_integration_test.cpp)
  target_link_libraries(runner_integration_test PRIVATE cabinet_runner_core Threads::Threads)
  if(CABINET_ARMADA_DRM)
    # The integration fixture traps the factory: every ordinary runner case
    # must avoid it, and the dual-screen fallback case must reach it once.
    target_link_options(runner_integration_test PRIVATE "LINKER:--wrap=_ZN9ArmadaDrm10try_createEP12SDL_Renderer")
    target_link_options(runner_integration_test PRIVATE "LINKER:--wrap=_ZN9ArmadaDrm15configure_videoEv")
    add_executable(armada_drm_geometry_test tests/armada_drm_geometry_test.cpp)
    target_link_libraries(armada_drm_geometry_test PRIVATE cabinet_runner_core)
    add_test(NAME armada_drm_geometry COMMAND armada_drm_geometry_test)
    set_tests_properties(armada_drm_geometry PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_VIDEODRIVER=dummy")
    add_executable(armada_drm_display_test tests/armada_drm_display_test.cpp)
    target_link_libraries(armada_drm_display_test PRIVATE cabinet_runner_core)
    target_link_options(armada_drm_display_test PRIVATE "LINKER:--wrap=SDL_RenderReadPixels")
    target_link_options(armada_drm_display_test PRIVATE "LINKER:--wrap=vkCreateSwapchainKHR" "LINKER:--wrap=vkQueuePresentKHR")
    # Manual only: this temporarily takes over the physical bottom panel.
  endif()
  add_dependencies(runner_integration_test cabinet_test_core)
  set(runner_cases async_audio runahead runahead_stats inheritance generic_settings restart hotkeys confirmations idle_menu timing stats contentless rom_extension all_options dual_screen frame_time multi_disc duplicate_presents)
  if(UNIX)
    list(APPEND runner_cases shutdown_signals)
  endif()
  foreach(CASE IN LISTS runner_cases)
    add_test(NAME runner_${CASE} COMMAND runner_integration_test "$<TARGET_FILE:cabinet_test_core>" "${CASE}")
    set_tests_properties(runner_${CASE} PROPERTIES
      ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 45)
  endforeach()
  add_executable(dual_screen_test tests/dual_screen_test.cpp)
  target_link_libraries(dual_screen_test PRIVATE cabinet_runner_core)
  add_test(NAME dual_screen COMMAND dual_screen_test)
  set_tests_properties(dual_screen PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy")

  add_executable(scaling_test tests/scaling_test.cpp)
  target_link_libraries(scaling_test PRIVATE cabinet_runner_core)
  add_test(NAME integer_scaling COMMAND scaling_test)
  set_tests_properties(integer_scaling PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy")

  add_executable(software_upload_test tests/software_upload_test.cpp)
  target_link_libraries(software_upload_test PRIVATE cabinet_runner_core)
  add_test(NAME software_upload COMMAND software_upload_test)

  add_executable(vulkan_video_test tests/vulkan_video_test.cpp)
  target_link_libraries(vulkan_video_test PRIVATE cabinet_runner_core)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(vulkan_video_test PRIVATE CABINET_TEST_QUEUE_WAIT_PROBE=1)
    target_link_libraries(vulkan_video_test PRIVATE Threads::Threads)
    target_link_options(vulkan_video_test PRIVATE "LINKER:--wrap=vkWaitForFences" "LINKER:--wrap=vkQueueSubmit")
  endif()
  option(CABINET_TEST_VULKAN "Run Vulkan tests requiring a display and Vulkan driver" OFF)
  if(CABINET_TEST_VULKAN)
    add_test(NAME vulkan_video COMMAND vulkan_video_test)
    add_test(NAME vulkan_video_fullscreen COMMAND vulkan_video_test --fullscreen)
    set_tests_properties(vulkan_video vulkan_video_fullscreen PROPERTIES TIMEOUT 60)
  endif()
  if(CABINET_BUILD_HOME)
    add_test(NAME core_bundle_integrity COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/core_bundle_test.py")
    add_test(NAME docker_build_dispatch COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/docker_build_test.py")
  endif()
  add_executable(text_test tests/text_test.cpp)
  target_link_libraries(text_test PRIVATE cabinet_text)
  add_test(NAME native_text COMMAND text_test)
  set_tests_properties(native_text PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy")
  add_test(NAME runner_help COMMAND cabinet-runner --help)
  add_test(NAME runner_help_short COMMAND cabinet-runner -h)
  add_test(NAME runner_help_rom COMMAND cabinet-runner --rom nonexistent.gbc --help)
  set_tests_properties(runner_help runner_help_short runner_help_rom PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=cabinet-help-must-not-open-a-window;SDL_VIDEO_DRIVER=cabinet-help-must-not-open-a-window"
    PASS_REGULAR_EXPRESSION "standalone libretro game runner")
  add_executable(core_options_test tests/core_options_test.cpp)
  target_link_libraries(core_options_test PRIVATE cabinet_runner_core)
  add_test(NAME core_options COMMAND core_options_test)
  set_tests_properties(core_options PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=dummy;SDL_VIDEODRIVER=dummy")
  add_executable(runner_options_test tests/runner_options_test.cpp)
  target_link_libraries(runner_options_test PRIVATE cabinet_runner_core)
  add_test(NAME runner_options COMMAND runner_options_test)
  add_executable(hardware_video_test tests/hardware_video_test.cpp)
  target_link_libraries(hardware_video_test PRIVATE cabinet_runner_core)
  find_program(CABINET_XVFB Xvfb)
  if(CABINET_XVFB)
    set(CABINET_XVFB_TEST "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_xvfb.py" "${CABINET_XVFB}")
    add_test(NAME hardware_video COMMAND ${CABINET_XVFB_TEST} $<TARGET_FILE:hardware_video_test> "${CMAKE_CURRENT_BINARY_DIR}/test-data/hardware-video")
    add_test(NAME hardware_video_gles2 COMMAND ${CABINET_XVFB_TEST} $<TARGET_FILE:hardware_video_test> "${CMAKE_CURRENT_BINARY_DIR}/test-data/gles2" gles2)
    set_tests_properties(hardware_video_gles2 PROPERTIES
      ENVIRONMENT "SDL_VIDEODRIVER=x11;SDL_VIDEO_DRIVER=x11;LIBGL_ALWAYS_SOFTWARE=1;MESA_GLES_VERSION_OVERRIDE=2.0" TIMEOUT 60)
    add_test(NAME hardware_video_gl21 COMMAND ${CABINET_XVFB_TEST} $<TARGET_FILE:hardware_video_test> "${CMAKE_CURRENT_BINARY_DIR}/test-data/gl21" gl21)
    set_tests_properties(hardware_video_gl21 PROPERTIES
      ENVIRONMENT "SDL_VIDEODRIVER=x11;SDL_VIDEO_DRIVER=x11;LIBGL_ALWAYS_SOFTWARE=1;MESA_GL_VERSION_OVERRIDE=2.1" TIMEOUT 60)
    set_tests_properties(hardware_video PROPERTIES
      ENVIRONMENT "SDL_VIDEODRIVER=x11;SDL_VIDEO_DRIVER=x11;LIBGL_ALWAYS_SOFTWARE=1" TIMEOUT 60)
  endif()
  add_executable(input_bindings_test tests/input_bindings_test.cpp)
  target_link_libraries(input_bindings_test PRIVATE cabinet_runner_core)
  add_test(NAME input_bindings COMMAND input_bindings_test "${CMAKE_CURRENT_BINARY_DIR}/test-data")
  set_tests_properties(input_bindings PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1")
  add_executable(frontend_test tests/frontend_test.cpp)
  target_link_libraries(frontend_test PRIVATE cabinet_runner_core)
  add_test(NAME controller_and_menu COMMAND frontend_test)
  set_tests_properties(controller_and_menu PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1")
  add_test(NAME shader_generation COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/build_shaders_test.py"
    --generated-dir "${CABINET_SHADER_OUTPUT_DIR}")
  add_executable(shader_test tests/shader_test.cpp)
  target_link_libraries(shader_test PRIVATE cabinet_runner_core)
  add_test(NAME shader_controls COMMAND shader_test)
  set_tests_properties(shader_controls PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy")
  if(CABINET_XVFB)
    set(CABINET_SHADER_TEST_BACKENDS opengl opengles2)
    if(CABINET_TEST_VULKAN)
      list(APPEND CABINET_SHADER_TEST_BACKENDS vulkan)
    endif()
    foreach(SHADER_BACKEND IN LISTS CABINET_SHADER_TEST_BACKENDS)
      add_test(NAME shader_${SHADER_BACKEND} COMMAND ${CABINET_XVFB_TEST} $<TARGET_FILE:shader_test> ${SHADER_BACKEND})
      set_tests_properties(shader_${SHADER_BACKEND} PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=x11;SDL_VIDEO_DRIVER=x11;LIBGL_ALWAYS_SOFTWARE=1" TIMEOUT 60)
    endforeach()
    set_property(TEST shader_opengles2 APPEND PROPERTY ENVIRONMENT "MESA_GLES_VERSION_OVERRIDE=2.0")
  endif()

  if(CABINET_BUILD_HOME)
    add_executable(appimage_update_test tests/appimage_update_test.cpp)
    target_link_libraries(appimage_update_test PRIVATE cabinet_home)
    add_test(NAME appimage_update COMMAND appimage_update_test)
    add_executable(home_log_test tests/home_log_test.cpp)
    target_link_libraries(home_log_test PRIVATE cabinet_home)
    add_test(NAME home_logging COMMAND home_log_test)
    add_test(NAME cli_help_logging COMMAND cabinet --log-level debug --help)
    add_test(NAME cli_help COMMAND cabinet --help)
    add_test(NAME cli_help_short COMMAND cabinet -h)
    set_tests_properties(cli_help cli_help_short cli_help_logging PROPERTIES
      ENVIRONMENT "SDL_VIDEODRIVER=cabinet-help-must-not-open-a-window;SDL_VIDEO_DRIVER=cabinet-help-must-not-open-a-window"
      PASS_REGULAR_EXPRESSION "game library and home window")
    add_executable(rom_archive_test tests/rom_archive_test.cpp)
    target_link_libraries(rom_archive_test PRIVATE cabinet_home)
    add_dependencies(rom_archive_test cabinet cabinet_test_core cabinet_test_path_core)
    add_test(NAME rom_archives COMMAND rom_archive_test "${CMAKE_CURRENT_BINARY_DIR}/test-data"
      "$<TARGET_FILE:cabinet_test_core>" "$<TARGET_FILE:cabinet_test_path_core>")
    set_tests_properties(rom_archives PROPERTIES TIMEOUT 20)
    add_executable(library_test tests/library_test.cpp)
    target_link_libraries(library_test PRIVATE cabinet_home)
    add_test(NAME library_storage COMMAND library_test "${CMAKE_CURRENT_BINARY_DIR}/test-data")
    add_executable(zip_core_selection_test tests/zip_core_selection_test.cpp)
    target_link_libraries(zip_core_selection_test PRIVATE cabinet_home)
    add_dependencies(zip_core_selection_test cabinet cabinet-runner cabinet_test_core cabinet_test_path_core)
    add_test(NAME zip_core_selection COMMAND zip_core_selection_test "$<TARGET_FILE:cabinet-runner>"
      "$<TARGET_FILE:cabinet_test_core>" "$<TARGET_FILE:cabinet_test_path_core>")
    set_tests_properties(zip_core_selection PROPERTIES TIMEOUT 20
      ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_AUDIODRIVER=dummy")
    add_executable(text_edit_test tests/text_edit_test.cpp)
    target_link_libraries(text_edit_test PRIVATE cabinet_home)
    add_test(NAME home_text_edit COMMAND text_edit_test)
    set_tests_properties(home_text_edit PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 10)
    add_executable(steamgriddb_test tests/steamgriddb_test.cpp)
    target_link_libraries(steamgriddb_test PRIVATE cabinet_home)
    add_test(NAME steamgriddb COMMAND steamgriddb_test)
    set_tests_properties(steamgriddb PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 15)
    add_executable(boxart_test tests/boxart_test.cpp)
    target_link_libraries(boxart_test PRIVATE cabinet_home)
    add_test(NAME boxart COMMAND boxart_test)
    set_tests_properties(boxart PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 15)
    add_executable(firmware_test tests/firmware_test.cpp)
    target_link_libraries(firmware_test PRIVATE cabinet_home)
    add_test(NAME firmware COMMAND firmware_test)
    add_executable(home_test tests/home_test.cpp)
    target_link_libraries(home_test PRIVATE cabinet_home)
    add_dependencies(home_test cabinet cabinet_test_core cabinet-runner)
    add_test(NAME home_window COMMAND home_test "${CMAKE_CURRENT_BINARY_DIR}/test-data" "$<TARGET_FILE:cabinet_test_core>" "$<TARGET_FILE:cabinet-runner>")
    set_tests_properties(home_window PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1")
  endif()

  set(CABINET_TEST_ROM "" CACHE FILEPATH "Optional user-provided ROM for local core integration tests")
  if(CABINET_TEST_ROM)
    if(NOT CABINET_LOCKED_CORES_DIR)
      string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" CABINET_TEST_ARCH)
      if(CABINET_TEST_ARCH STREQUAL "arm64")
        set(CABINET_TEST_ARCH aarch64)
      endif()
      set(CABINET_LOCKED_CORES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/cores/${CABINET_TEST_ARCH}")
    endif()
    set(CABINET_TEST_CORE "${CABINET_LOCKED_CORES_DIR}/gambatte_libretro${CMAKE_SHARED_LIBRARY_SUFFIX}" CACHE FILEPATH "Gambatte core used for local integration tests")
    add_executable(session_test tests/session_test.cpp)
    target_link_libraries(session_test PRIVATE cabinet_runner_core)
    target_compile_definitions(session_test PRIVATE CABINET_CORE_PATH="${CABINET_TEST_CORE}")
    add_test(NAME core_state_roundtrip COMMAND session_test "${CABINET_TEST_ROM}" "${CMAKE_CURRENT_BINARY_DIR}/test-data/core-state")
    add_test(NAME paused_core COMMAND cabinet-runner --rom "${CABINET_TEST_ROM}"
      --core "${CABINET_TEST_CORE}" --paused --frames 20
      --data-dir "${CMAKE_CURRENT_BINARY_DIR}/test-data/paused-core")
    set_tests_properties(paused_core PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_AUDIODRIVER=dummy"
      PASS_REGULAR_EXPRESSION "Presented 1 video frames" TIMEOUT 10)
    if(CABINET_BUILD_HOME)
      add_executable(game_process_test tests/game_process_test.cpp)
      target_link_libraries(game_process_test PRIVATE cabinet_home)
      add_test(NAME library_game_launch COMMAND game_process_test "$<TARGET_FILE:cabinet-runner>" "${CABINET_TEST_ROM}")
      set_tests_properties(library_game_launch PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_VIDEO_DRIVER=dummy;SDL_AUDIODRIVER=dummy;XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-data"
        TIMEOUT 30)
    endif()
  endif()
  # SDL and subprocesses honor TMPDIR. Give each test its own namespace and
  # working directory so parallel CTest jobs cannot share saves/configuration.
  get_property(CABINET_TEST_NAMES DIRECTORY PROPERTY TESTS)
  foreach(TEST_NAME IN LISTS CABINET_TEST_NAMES)
    set(TEST_SCRATCH "${CMAKE_CURRENT_BINARY_DIR}/test-work/${TEST_NAME}")
    file(MAKE_DIRECTORY "${TEST_SCRATCH}/tmp")
    set_tests_properties(${TEST_NAME} PROPERTIES WORKING_DIRECTORY "${TEST_SCRATCH}")
    set_property(TEST ${TEST_NAME} APPEND PROPERTY ENVIRONMENT "TMPDIR=${TEST_SCRATCH}/tmp")
  endforeach()
endif()
