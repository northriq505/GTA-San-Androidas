set(MA_REMILL_INCLUDE "${MACANDREAS_REMILL_PREFIX}/install/include")
if(NOT EXISTS "${MA_REMILL_INCLUDE}/remill/Arch/X86/Runtime/State.h")
    if(ANDROID)
        # The Android preset exists only to build libma_host.so.
        message(FATAL_ERROR "libma_host.so needs Remill headers under ${MA_REMILL_INCLUDE}: "
                            "set MACANDREAS_REMILL_PREFIX or run tools/recomp/setup-remill.sh")
    endif()
    message(STATUS "sa-host skipped: Remill headers not found under ${MA_REMILL_INCLUDE}")
    return()
endif()

add_subdirectory("${CMAKE_SOURCE_DIR}/interp" "${CMAKE_BINARY_DIR}/interp")

if(APPLE)
    enable_language(OBJCXX)
endif()

add_library(sa-host-core OBJECT
    src/guest_memory.cpp
    src/thread.cpp
    src/thunks.cpp
    src/dispatch.cpp
    src/difftest.cpp
    src/crash.cpp
    src/win32/process.cpp
    src/win32/kernel32.cpp
    src/win32/text.cpp
    src/win32/small_modules.cpp
    src/win32/user32.cpp
    src/win32/keymap.cpp
    src/win32/wsprintf.cpp
    src/win32/sync.cpp
    src/win32/seh.cpp
    src/win32/paths.cpp
    src/win32/files.cpp
    src/win32/img_archive.cpp
    src/win32/com.cpp
    src/win32/ddraw.cpp
    src/win32/dsound.cpp
    src/win32/dinput8.cpp
    src/win32/dshow.cpp
    src/win32/vorbisfile.cpp
    src/audio/mix.cpp
    src/audio/stream.cpp
    src/input/input_state.cpp
    src/input/keys.cpp
    src/jobs/topology.cpp
    src/jobs/job_system.cpp
    src/jobs/texture_jobs.cpp
    src/jobs/async_texture.cpp
    src/native/natives.cpp
    src/native/cleo.cpp
    src/native/project2dfx.cpp
    src/native/project2dfx_traffic.cpp
    src/native/graphics.cpp
    src/native/highfps.cpp
    src/native/menu_frontend.cpp
    src/native/silentpatch.cpp
    src/native/trainer.cpp
    src/native/widescreen.cpp
    src/native/widescreen_hud.cpp
    src/mod_settings.cpp
    src/camera_pin.cpp
    src/guest_calls.cpp
    src/manifest_runtime.cpp
    src/settings.cpp
    src/platform/present_fit.cpp
    src/perf.cpp
    src/bench/bench.cpp
    src/bench/bench_parse.cpp
    src/shadow.cpp
    src/gfx/ff.cpp
    src/gfx/post.cpp
    src/gfx/retire.cpp
    src/gfx/cmd_queue.cpp
    src/gfx/render_thread.cpp
    src/platform/energy_policy.cpp
    src/gfx/sm.cpp
    src/gfx/sm_msl.cpp
    src/gfx/formats.cpp
    src/gfx/d3d9.cpp
    src/media/movie.cpp
    src/media/pl_mpeg_impl.c
)
if(APPLE)
    target_sources(sa-host-core PRIVATE
        src/audio/output.mm
        src/input/gamepad.mm
        src/gfx/renderer_metal.mm
        src/platform/window.mm)
    set_source_files_properties(src/gfx/renderer_metal.mm src/platform/window.mm src/audio/output.mm
        src/input/gamepad.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
elseif(ANDROID)
    target_sources(sa-host-core PRIVATE
        src/audio/output_android.cpp
        src/input/gamepad_android.cpp
        src/gfx/renderer_gles.cpp
        src/gfx/bc_decode.cpp
        src/platform/window_android.cpp
        src/platform/energy_android.cpp
        src/caps/caps.cpp
        src/caps/features.cpp)
    # Native Vulkan backend (docs/modern 02/VK1): selected only with
    # MA_RENDERER=vulkan; GLES on ANGLE stays the default.
    include(${CMAKE_CURRENT_SOURCE_DIR}/src/gfx/vk/vk_backend.cmake)
    target_link_libraries(sa-host-core PUBLIC ma_vk_backend)
else()
    message(FATAL_ERROR "sa-host has platform layers for macOS and Android only")
endif()
set_source_files_properties(src/media/pl_mpeg_impl.c PROPERTIES COMPILE_OPTIONS "-w")
set_source_files_properties(src/native/project2dfx_traffic.cpp PROPERTIES COMPILE_OPTIONS "-O2")
target_include_directories(sa-host-core PUBLIC src)
set(MA_LUNAR_PNG "${CMAKE_SOURCE_DIR}/mods/silentpatch/lunar64.png")
file(READ "${MA_LUNAR_PNG}" MA_LUNAR_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," MA_LUNAR_BYTES "${MA_LUNAR_HEX}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/lunar64_png.inc" CONTENT "${MA_LUNAR_BYTES}\n" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MA_LUNAR_PNG}")
set(MA_SALODLIGHTS_DAT "${CMAKE_SOURCE_DIR}/mods/project2dfx/data/SALodLights.dat")
file(READ "${MA_SALODLIGHTS_DAT}" MA_SALODLIGHTS_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," MA_SALODLIGHTS_BYTES "${MA_SALODLIGHTS_HEX}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/salodlights_dat.inc" CONTENT "${MA_SALODLIGHTS_BYTES}\n" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MA_SALODLIGHTS_DAT}")
target_include_directories(sa-host-core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(sa-host-core SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/third_party/pl_mpeg")
target_include_directories(sa-host-core SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/third_party/project2dfx")
if(ANDROID)
    # Cross-built by tools/android/build-deps.sh; the NDK toolchain restricts
    # find_* to its sysroot, so the prefix is passed explicitly.
    set(MA_ANDROID_DEPS_PREFIX "${CMAKE_SOURCE_DIR}/.cache/android-deps/install"
        CACHE PATH "libogg/libvorbis for arm64-v8a (tools/android/build-deps.sh)")
    if(NOT EXISTS "${MA_ANDROID_DEPS_PREFIX}/lib/libvorbisfile.a")
        message(FATAL_ERROR "Missing ${MA_ANDROID_DEPS_PREFIX}/lib/libvorbisfile.a: run tools/android/build-deps.sh")
    endif()
    set(MA_VORBIS_INCLUDE "${MA_ANDROID_DEPS_PREFIX}/include")
    set(MA_OGG_INCLUDE "${MA_ANDROID_DEPS_PREFIX}/include")
    set(MA_VORBISFILE_LIB "${MA_ANDROID_DEPS_PREFIX}/lib/libvorbisfile.a")
    set(MA_VORBIS_LIB "${MA_ANDROID_DEPS_PREFIX}/lib/libvorbis.a")
    set(MA_OGG_LIB "${MA_ANDROID_DEPS_PREFIX}/lib/libogg.a")
else()
    find_path(MA_VORBIS_INCLUDE vorbis/vorbisfile.h HINTS /opt/homebrew/opt/libvorbis/include REQUIRED)
    find_path(MA_OGG_INCLUDE ogg/ogg.h HINTS /opt/homebrew/opt/libogg/include REQUIRED)
    find_library(MA_VORBISFILE_LIB NAMES libvorbisfile.a HINTS /opt/homebrew/opt/libvorbis/lib REQUIRED)
    find_library(MA_VORBIS_LIB NAMES libvorbis.a HINTS /opt/homebrew/opt/libvorbis/lib REQUIRED)
    find_library(MA_OGG_LIB NAMES libogg.a HINTS /opt/homebrew/opt/libogg/lib REQUIRED)
endif()
target_include_directories(sa-host-core SYSTEM PRIVATE "${MA_VORBIS_INCLUDE}" "${MA_OGG_INCLUDE}")
target_link_libraries(sa-host-core PRIVATE "${MA_VORBISFILE_LIB}" "${MA_VORBIS_LIB}" "${MA_OGG_LIB}")
target_include_directories(sa-host-core SYSTEM PUBLIC "${MA_REMILL_INCLUDE}")
target_link_libraries(sa-host-core PUBLIC MacAndreas::loader MacAndreas::manifest MacAndreas::settings ma_interp)
if(APPLE)
    target_link_libraries(sa-host-core PUBLIC
        "-framework CoreGraphics" "-framework AppKit" "-framework Metal" "-framework QuartzCore" "-framework ImageIO"
        "-framework AudioToolbox" "-framework CoreAudio" "-framework GameController")
elseif(ANDROID)
    # MA_ANDROID_ANGLE_DIR=<dir with libEGL_angle.so + libGLESv2_angle.so>
    # links GL ES against ANGLE (GLES over Vulkan) shipped inside the APK.
    # Adreno 6xx's native GLES driver corrupts this renderer's frames (black
    # world/sky, ground stripes); the same command stream is clean on ANGLE.
    set(MA_ANDROID_ANGLE_DIR "" CACHE PATH "ANGLE libs to link and bundle instead of the system GLES driver")
    if(MA_ANDROID_ANGLE_DIR)
        set(MA_GLES_LIBS "${MA_ANDROID_ANGLE_DIR}/libEGL_angle.so" "${MA_ANDROID_ANGLE_DIR}/libGLESv2_angle.so")
    else()
        set(MA_GLES_LIBS EGL GLESv3)
    endif()
    target_link_libraries(sa-host-core PUBLIC android log aaudio jnigraphics ${MA_GLES_LIBS} ${CMAKE_DL_LIBS})
endif()
target_compile_options(sa-host-core PUBLIC -Wno-unused-parameter -Wno-pedantic -Wno-gnu-anonymous-struct
    -Wno-nested-anon-types)

if(ANDROID)
    # Packaged in the APK as lib/arm64-v8a/libma_host.so. The recompiled game
    # library resolves the host symbols it imports (ma_guest_base, __remill_*)
    # from this library, so they stay exported.
    add_library(ma_host SHARED src/main.cpp src/platform/android_entry.cpp src/platform/android_jni.cpp)
    target_compile_definitions(ma_host PRIVATE MA_HOST_MAIN_AS_LIBRARY=1)
    target_link_libraries(ma_host PRIVATE sa-host-core)
    target_link_options(ma_host PRIVATE -Wl,--no-undefined -Wl,-z,max-page-size=16384)
    return()
endif()

add_executable(sa-host src/main.cpp)
target_link_libraries(sa-host PRIVATE sa-host-core)
set_target_properties(sa-host PROPERTIES ENABLE_EXPORTS ON)
