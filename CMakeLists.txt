cmake_minimum_required(VERSION 3.25)

# Minimum macOS version (before project()): same as VCPKG_OSX_DEPLOYMENT_TARGET in cmake/triplets/arm64-osx.cmake.
if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
  set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0 CACHE STRING "Minimum macOS version")
endif()

project(new-omikron VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(OMIKRON_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

find_package(SDL3 CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(doctest CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

include(cmake/game_data.cmake)

# Common options (warnings, sanitizers). MSVC (and clang-cl) on one side, GCC and Clang on the other.
add_library(omikron_options INTERFACE)
if(MSVC)
  # `/utf-8`: sources are UTF-8 (non-ASCII characters in comments and strings). `_USE_MATH_DEFINES`: `M_PI`. `NOMINMAX`: no
  # `min` / `max` macros when a header pulls in `<windows.h>`.
  target_compile_options(omikron_options INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /bigobj)
  # No name-shadowing warnings (C4456 local, C4457 parameter, C4458 member): Clang and GCC do not give them either (no `-Wshadow`).
  target_compile_options(omikron_options INTERFACE /wd4456 /wd4457 /wd4458)
  target_compile_definitions(omikron_options INTERFACE _USE_MATH_DEFINES NOMINMAX _CRT_SECURE_NO_WARNINGS)
  # No `a*b+c` fusion into FMA (see below): `/fp:precise` does not contract, clang-cl does (like Clang).
  target_compile_options(omikron_options INTERFACE /fp:precise)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    target_compile_options(omikron_options INTERFACE /clang:-ffp-contract=off)
  endif()
  if(OMIKRON_SANITIZE)
    # MSVC has no UBSan; ASan rejects the default Debug `/RTC` checks.
    string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    target_compile_options(omikron_options INTERFACE /fsanitize=address)
    # vcpkg dependencies (spdlog, fmt) are built without ASan: without the STL container annotations the linker accepts
    # the mix (otherwise LNK2038 "annotate_string / annotate_vector / annotate_optional").
    target_compile_definitions(omikron_options INTERFACE _DISABLE_STL_ANNOTATION)
  endif()
else()
  target_compile_options(omikron_options INTERFACE -Wall -Wextra -Wpedantic)
  # No `a*b+c` fusion into FMA: Clang does it by default on arm64, not on x86-64. Without this, rounding (and so bit-exact results against the original) would depend on the CPU.
  target_compile_options(omikron_options INTERFACE -ffp-contract=off)
  if(OMIKRON_SANITIZE)
    target_compile_options(omikron_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(omikron_options INTERFACE -fsanitize=address,undefined)
  endif()
endif()

# pl_mpeg (phoboslab, MIT license, single header vendored in third_party/pl_mpeg): decoder for the `FLIS\*.mpg` videos (MPEG-1 system, video and Layer II audio). Built separately, without our warnings.
add_library(pl_mpeg STATIC third_party/pl_mpeg/pl_mpeg.c)
target_include_directories(pl_mpeg SYSTEM PUBLIC third_party/pl_mpeg)
target_compile_options(pl_mpeg PRIVATE $<IF:$<BOOL:${MSVC}>,/w,-w>)

# Engine library: everything but main.cpp, so the tests link it too.
add_library(omikron_core STATIC
  src/core/frame_clock.cpp
  src/core/frame_timing.cpp
  src/core/game_files.cpp
  src/core/game_locator.cpp
  src/core/game_random.cpp
  src/core/game_models.cpp
  src/core/text.cpp
  src/core/session_record.cpp
  src/core/trace_writer.cpp
  src/core/version.cpp
  src/formats/animation.cpp
  src/formats/morph_3dm.cpp
  src/formats/camera_record.cpp
  src/formats/ctl.cpp
  src/formats/effects.cpp
  src/formats/scene_effects.cpp
  src/formats/fnt.cpp
  src/formats/wav.cpp
  src/formats/mpeg_movie.cpp
  src/audio/adpcm.cpp
  src/audio/adp_stream.cpp
  src/audio/sound_device.cpp
  src/formats/bmp.cpp
  src/formats/mpt.cpp
  src/formats/wre.cpp
  src/formats/opt.cpp
  src/game/animation_math.cpp
  src/game/animation_state.cpp
  src/game/area_transition.cpp
  src/game/character_control.cpp
  src/game/collision_entries.cpp
  src/game/combat_log.cpp
  src/game/weather.cpp
  src/game/async_files.cpp
  src/game/head_aim.cpp
  src/game/collision_math.cpp
  src/game/collision_query.cpp
  src/game/collision_sweep.cpp
  src/game/collision_world.cpp
  src/game/dialogue.cpp
  src/game/duel.cpp
  src/game/effect_sprites.cpp
  src/game/effect_system.cpp
  src/game/game_audio.cpp
  src/game/effect_paths.cpp
  src/game/object_voices.cpp
  src/game/shooter.cpp
  src/game/shooter_ai.cpp
  src/game/shooter_behaviour.cpp
  src/game/shooter_astaroth.cpp
  src/game/shooter_fire.cpp
  src/game/shooter_hit.cpp
  src/game/shooter_move.cpp
  src/game/shooter_player.cpp
  src/game/shooter_state.cpp
  src/game/fight_grid.cpp
  src/game/game_loop.cpp
  src/game/game_timer.cpp
  src/game/screen_fade.cpp
  src/game/i2d.cpp
  src/game/intro_movies.cpp
  src/game/joystick.cpp
  src/game/ui_objects.cpp
  src/game/ui_particles.cpp
  src/game/ui_object_text.cpp
  src/game/ui_providers.cpp
  src/game/sneak.cpp
  src/game/save_slot_text.cpp
  src/game/save_thumbnail.cpp
  src/game/start_menu.cpp
  src/game/settings.cpp
  src/game/text_font.cpp
  src/game/text_font_vector.cpp
  src/game/text_layout.cpp
  src/game/text_message.cpp
  src/game/text_menu.cpp
  src/game/speech_morph.cpp
  src/game/shop_screen.cpp
  src/game/terminal_screen.cpp
  src/game/combination_locks.cpp
  src/game/multiplan_screen.cpp
  src/game/highscore_screen.cpp
  src/game/hud.cpp
  src/game/radar.cpp
  src/game/hud_draw.cpp
  src/game/display_modes.cpp
  src/game/engine_settings.cpp
  src/game/options_screen.cpp
  src/game/key_names.cpp
  src/game/pause_menu.cpp
  src/game/ui_draw.cpp
  src/game/ui_hooks.cpp
  src/game/ui_scene_hooks.cpp
  src/game/ui_scenes.cpp
  src/game/ui_text.cpp
  src/game/ui_timers.cpp
  src/game/game_session.cpp
  src/game/character_physics.cpp
  src/game/character_update.cpp
  src/game/material_pool.cpp
  src/game/md_messages.cpp
  src/game/nav_map.cpp
  src/game/passer_moves.cpp
  src/game/passer_shadow.cpp
  src/game/passers.cpp
  src/game/traffic_camera.cpp
  src/game/slider_drive.cpp
  src/game/camera.cpp
  src/game/cloud_overlay.cpp
  src/game/player_controller.cpp
  src/game/perso.cpp
  src/game/projectile_nodes.cpp
  src/game/perso_moves.cpp
  src/game/placed_character.cpp
  src/game/scenario_engine.cpp
  src/game/scenario_zones.cpp
  src/game/scene_graph.cpp
  src/game/scene_nodes.cpp
  src/game/sky.cpp
  src/game/object_lists.cpp
  src/game/scene_objects.cpp
  src/game/scene_polygons.cpp
  src/game/scene_scripts.cpp
  src/game/scene_slots.cpp
  src/game/skeleton_pose.cpp
  src/game/tag_characters.cpp
  src/game/world.cpp
  src/formats/iam_area.cpp
  src/formats/iam_container.cpp
  src/formats/iam_global.cpp
  src/formats/iam_dialog.cpp
  src/formats/iam_objects.cpp
  src/formats/iam_scene.cpp
  src/formats/iam_state.cpp
  src/formats/save_games.cpp
  src/formats/scx.cpp
  src/formats/iam_units.cpp
  src/formats/lzss.cpp
  src/formats/three_do.cpp
  src/formats/three_dt.cpp
  src/render/model_mesh.cpp
  src/render/projection.cpp
  src/render/billboards.cpp
  src/render/cpu_pipeline.cpp
  src/render/draw_list.cpp
  src/render/ui_command_list.cpp
  src/render/ui_raster.cpp
  src/render/screen_noise.cpp
  src/render/screen_fade_noise.cpp
  src/render/scene_layer.cpp
  src/render/scene_raster.cpp
  src/render/model_pages.cpp
  src/render/light_fade.cpp
  src/render/lighting.cpp
  src/render/crowd.cpp
  src/render/world_scene.cpp
  src/game/character_shadow.cpp
  src/render/day_cycle.cpp
  src/render/env_animation.cpp
  src/render/scene_mesh.cpp
  src/vm/tag_disasm.cpp
  src/vm/tag_interpreter.cpp
  src/vm/tag_opcodes.cpp
  src/vm/tag_script_refs.cpp
  src/vm/tag_trace.cpp
)
target_include_directories(omikron_core PUBLIC src)
target_sources(omikron_core PRIVATE ${OMIKRON_GAME_TABLES})  # generated from Runtime.exe, see cmake/game_data.cmake

# Version number (`core/version.cpp`): `git describe` on every build, see cmake/version.cmake.
set(OMIKRON_VERSION_HEADER ${CMAKE_BINARY_DIR}/generated/version_generated.h)
add_custom_target(omikron_version
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${OMIKRON_VERSION_HEADER} -DFALLBACK=${PROJECT_VERSION} -P ${CMAKE_SOURCE_DIR}/cmake/version.cmake
  BYPRODUCTS ${OMIKRON_VERSION_HEADER}
  COMMENT "Version number")
add_dependencies(omikron_core omikron_version)
target_include_directories(omikron_core PRIVATE ${CMAKE_BINARY_DIR}/generated)
# `imstb_truetype.h` (stb_truetype, the copy shipped with imgui) for `game/text_font_vector`: header only, the imgui library is not linked into the core.
get_target_property(OMIKRON_IMGUI_INCLUDES imgui::imgui INTERFACE_INCLUDE_DIRECTORIES)
target_include_directories(omikron_core SYSTEM PRIVATE ${OMIKRON_IMGUI_INCLUDES})
target_link_libraries(omikron_core PUBLIC omikron_options glm::glm spdlog::spdlog PRIVATE pl_mpeg)

# Graphical development modules (window, ImGui, GPU rendering, game view, viewers) shared by the game and the viewer.
add_library(omikron_debug STATIC
  src/debug/app_log.cpp
  src/debug/app_window.cpp
  src/debug/audio_output.cpp
  src/debug/gpu_upload.cpp
  src/debug/gpu_shaders.cpp
  src/debug/imgui_layer.cpp
  src/debug/model_viewer.cpp
  src/debug/o3de_renderer.cpp
  src/debug/ssao_renderer.cpp
  src/debug/film_grain_renderer.cpp
  src/debug/ui_renderer.cpp
  src/debug/model_textures.cpp
  src/debug/game_view.cpp
  src/debug/game_dir_prompt.cpp
  src/debug/startup_modifier.cpp
  src/debug/dinput_keys.cpp
  src/debug/gamepad.cpp
  src/debug/movie_player.cpp
  src/debug/trace_inputs.cpp
  src/debug/texture_viewer.cpp
)
target_link_libraries(omikron_debug PUBLIC omikron_core SDL3::SDL3 imgui::imgui)
if(APPLE)
  target_link_libraries(omikron_debug PRIVATE "-framework CoreGraphics")  # Shift state at startup (startup_modifier)
endif()

# The game: `new-omikron` (a window, the engine, the UI; command-line arguments are for debugging).
# On Windows, a windowed program (WINDOWS subsystem: no black console at launch; the log goes to the launching terminal's console and to a file, `debug/app_log`).
add_executable(new-omikron WIN32 src/main.cpp)
target_link_libraries(new-omikron PRIVATE omikron_debug)
if(WIN32)
  # Icon and Explorer version info (packaging/windows).
  set(OMIKRON_ICON_ICO ${CMAKE_SOURCE_DIR}/resources/icon/new-omikron.ico)
  configure_file(packaging/windows/new-omikron.rc.in ${CMAKE_BINARY_DIR}/new-omikron.rc @ONLY)
  target_sources(new-omikron PRIVATE ${CMAKE_BINARY_DIR}/new-omikron.rc)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # The Linux package must depend on glibc only (built on Ubuntu 22.04, glibc 2.35): libstdc++ and libgcc linked statically.
  target_link_options(new-omikron PRIVATE -static-libstdc++ -static-libgcc)
endif()

# Development viewers (3DT textures, 3DO geometry, area scenery, animations).
add_executable(omikron-viewer src/viewer_main.cpp)
target_link_libraries(omikron-viewer PRIVATE omikron_debug)

# Headless development tool: disassembles and runs tag scripts, with a trace in the oracle trace format.
add_executable(tagrun src/tools/tagrun.cpp)
target_link_libraries(tagrun PRIVATE omikron_core)

# Headless scan of the game corpus: every tag script and every file an engine loader can read.
add_executable(corpus src/tools/corpus.cpp)
target_link_libraries(corpus PRIVATE omikron_core)

enable_testing()
add_subdirectory(tests)

# Distribution packages (README.txt, licenses, .app, .zip, .tar.gz): see cmake/packaging.cmake.
include(cmake/packaging.cmake)
