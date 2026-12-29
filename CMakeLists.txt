cmake_minimum_required(VERSION 3.25)
project(SwitchGamesRecomp C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# P4AU target: games/p4au/ holds the game-specific code (game.cpp: nx/game.h); the shared runtime is the rest.
set(NX_GAME "p4au" CACHE STRING "Game to build (a folder under games/)")
set(NX_GAME_DIR "${CMAKE_SOURCE_DIR}/games/${NX_GAME}")
if(NOT EXISTS "${NX_GAME_DIR}/game.cpp")
    message(FATAL_ERROR "games/${NX_GAME}/game.cpp not found")
endif()

# Generated code of the game (python -m recomp <nso> <gen dir>/<module> --name <module> --base ...). Never committed.
set(NX_GEN_DEFAULT "${CMAKE_SOURCE_DIR}/private/${NX_GAME}/gen")
set(NX_GEN_DIR "${NX_GEN_DEFAULT}" CACHE PATH "Recompiled module sources")

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Wno-unused-label -Wno-unused-value -Wno-parentheses-equality -Wno-unused-variable
                        -Wno-unused-but-set-variable -Wno-constant-logical-operand -Wno-unused-function)
    if(WIN32 AND NOT MSVC)
        add_compile_options(-Wno-deprecated-declarations)
    endif()
endif()
if(MSVC)
    add_compile_options(/arch:AVX2)
endif()
if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# Standalone unit tests of runtime pieces that build without the game: ctest.
option(NX_TESTS "Build the standalone unit tests" OFF)
# The public build: no log file and no file-triggered diagnostics (runtime/src/platform.h kDiagnostics).
option(NX_RELEASE "Public build: no nx.log file, no file-triggered diagnostics" OFF)
option(NX_DIAGNOSTICS "Unified low-overhead diagnostics (video, buffers, render lock, audio) for Test Shoo" OFF)
# Performance experiments for the x86-64 Linux/PC build, both off by default (the -O2 build is the tested one).
# NX_OPT3 trades a little binary size for more inlining/vectorization in the recompiled game code; NX_LTO lets the
# linker optimize across the runtime and the game modules. Measure before keeping either on: -ffp-contract=off is
# never touched, so the Switch's floating-point rounding is unchanged either way.
option(NX_OPT3 "Build the game modules and runtime with -O3 instead of -O2 (x86-64 Linux; measure first)" OFF)
option(NX_LTO "Enable link-time optimization (ThinLTO on clang) for the game modules and runtime (measure first)" OFF)

# Native execution (runtime/src/nce): the game's own AArch64 code from the player's exefs runs on the host CPU, so the
# build holds no game code at all (Android and other AArch64 hosts). Without it, the recompiled modules are linked in.
option(NX_NCE "Run the game's own code from the player's exefs natively (AArch64 hosts): no recompiled code" OFF)
if(NX_NCE)
    if(NOT (ANDROID OR CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64"))
        message(FATAL_ERROR "NX_NCE needs an AArch64 host (Android arm64-v8a)")
    endif()
    set(NX_GAME_LIBS "")
else()
    set(NX_GAME_LIBS game_main game_sdk)
endif()

# NX_LTO rides on CMake's interprocedural-optimization support ( ThinLTO on clang ); if the toolchain cannot do it,
# warn and carry on with the normal build rather than failing.
set(NX_IPO_OK FALSE)
if(NX_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT NX_IPO_OK OUTPUT NX_IPO_MSG)
    if(NOT NX_IPO_OK)
        message(WARNING "NX_LTO is on but interprocedural optimization is not supported here: ${NX_IPO_MSG}")
    endif()
endif()

if(NX_TESTS AND NOT ANDROID)
    enable_testing()
    add_executable(gpu_pick_test tests/gpu_pick_test.cpp runtime/src/nvn/nvn_gpu_pick.cpp)
    target_compile_definitions(gpu_pick_test PRIVATE NX_GPU_PICK_STANDALONE)
    target_include_directories(gpu_pick_test PRIVATE runtime/src/nvn)
    add_test(NAME gpu_pick COMMAND gpu_pick_test)
    add_executable(tiling_test tests/tiling_test.cpp runtime/src/nvn/nvn_tiling.cpp)
    target_include_directories(tiling_test PRIVATE runtime/src/nvn)
    add_test(NAME tiling COMMAND tiling_test --selftest)
    add_executable(astc_test tests/astc_test.cpp runtime/src/nvn/nvn_astc.cpp)
    target_include_directories(astc_test PRIVATE runtime/src/nvn)
    add_test(NAME astc COMMAND astc_test --selftest)
    add_executable(keymap_test tests/keymap_test.cpp runtime/src/keymap.cpp)
    target_include_directories(keymap_test PRIVATE runtime/src)
    add_test(NAME keymap COMMAND keymap_test)
endif()

# Private rollback-netplay relay (tools/netplay_relay): pairs host/client by room and forwards NXNP with optional
# latency/jitter, for local tests or a server without opening ports between peers.
if(UNIX AND NOT ANDROID)
    add_executable(netplay_relay tools/netplay_relay/relay.cpp)
    target_include_directories(netplay_relay PRIVATE runtime/src/netplay)
    target_compile_options(netplay_relay PRIVATE -Wall -Wextra)
endif()

# Without the generated code (a checkout with no game data) only the tests above are built.
file(GLOB NX_GEN_PROBE "${NX_GEN_DIR}/main/*.cpp")
if(NOT NX_GEN_PROBE AND NOT NX_NCE)
    message(WARNING "No generated code in ${NX_GEN_DIR}/main: building the unit tests only")
    return()
endif()

if(NOT NX_NCE)
foreach(mod main sdk)
    file(GLOB src CONFIGURE_DEPENDS "${NX_GEN_DIR}/${mod}/*.cpp")
    add_library(game_${mod} STATIC ${src})
    target_include_directories(game_${mod} PRIVATE runtime/include "${NX_GEN_DIR}/${mod}")
    if(ANDROID)
        # Hidden visibility: calls between recompiled functions are direct, not through the PLT.
        # armv8-a+crypto: cpu.h's AES/SHA paths need __ARM_FEATURE_AES/SHA2 (the NDK default armv8-a has neither).
        # Not armv8.2-a: Cortex-A53/A73 phones (Snapdragon 685) are ARMv8.0 and its LSE atomics were SIGILL; the
        # compiler's outline atomics still use LSE where the CPU has it.
        if(ANDROID_ABI STREQUAL "x86_64")  # the emulator on a PC: no FMA contraction, as the Linux build
            target_compile_options(game_${mod} PRIVATE -O2 -fPIC -fvisibility=hidden -fno-semantic-interposition
                                   -march=x86-64-v2 -ffp-contract=off)
        else()
            target_compile_options(game_${mod} PRIVATE -O2 -fPIC -fvisibility=hidden -fno-semantic-interposition
                                   -march=armv8-a+crypto)
        endif()
    elseif(APPLE)
        target_compile_options(game_${mod} PRIVATE -O2 -fvisibility=hidden)
    elseif(UNIX)
        # Linux x86-64: AVX2/FMA/BMI as the Windows build (/arch:AVX2); no FMA contraction, so a guest fmul + fadd
        # rounds twice, as on the Switch.
        target_compile_options(game_${mod} PRIVATE -O2 -fvisibility=hidden -march=x86-64-v3 -ffp-contract=off)
        if(NX_OPT3)
            target_compile_options(game_${mod} PRIVATE -O3)  # listed after -O2, so it is the one that applies
        endif()
        if(NX_LTO AND NX_IPO_OK)
            set_target_properties(game_${mod} PROPERTIES INTERPROCEDURAL_OPTIMIZATION ON)
        endif()
    elseif(WIN32 AND NOT MSVC)
        # Portable MinGW/Zig toolchain on Windows: same ISA and rounding as the MSVC/clang-cl build.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(game_${mod} PRIVATE -O2 -march=x86-64-v3 -ffp-contract=off)
        else()
            target_compile_options(game_${mod} PRIVATE -O2 -march=x86_64_v3 -ffp-contract=off)
        endif()
    endif()
endforeach()
endif()

set(NX_RUNTIME_SOURCES
    runtime/src/main.cpp
    runtime/src/sampler.cpp
    runtime/src/loader.cpp
    runtime/src/memory.cpp
    runtime/src/kernel.cpp
    runtime/src/kernel_watch.cpp
    runtime/src/ipc.cpp
    runtime/src/svc_am.cpp
    runtime/src/svc_set.cpp
    runtime/src/svc_misc.cpp
    runtime/src/svc_time.cpp
    runtime/src/svc_process.cpp
    runtime/src/svc_bsd.cpp
    runtime/src/svc_ssl.cpp
    runtime/src/hle_fs.cpp
    runtime/src/svc_account.cpp
    runtime/src/users.cpp
    runtime/src/hle_ro.cpp
    runtime/src/hle_vi.cpp
    runtime/src/hle_hid.cpp
    runtime/src/hle_swkbd.cpp
    runtime/src/hle_net.cpp
    runtime/src/hle_audio.cpp
    runtime/src/hle_pl.cpp
    runtime/src/hle_fiber.cpp
    runtime/src/hle_movie.cpp
    runtime/src/diagnostics.cpp
    runtime/src/mp4_demux.cpp
    runtime/src/hle_opus.cpp
    runtime/src/input_script.cpp
    runtime/src/keymap.cpp
    runtime/src/debug_menu.cpp
    runtime/src/touch_layout.cpp
    runtime/src/controller_icons.cpp
    runtime/src/custom_ost.cpp
    runtime/src/custom_ost_net.cpp
    third_party/clhca/clhca.c
    runtime/src/perf_hint.cpp
    runtime/src/frame_stats.cpp
    runtime/src/write_watch.cpp
    runtime/src/netplay/determinism.cpp
    runtime/src/netplay/snapshot.cpp
    runtime/src/netplay/rewind.cpp
    runtime/src/netplay/netplay.cpp
    runtime/src/netplay/red.cpp
    runtime/src/nvn/nvn_caps.cpp
    runtime/src/nvn/nvn_renderpass.cpp
    runtime/src/nvn/nvn_gpu_busy.cpp
    runtime/src/nvn/nvn_janitor.cpp
    runtime/src/nvn/nvn_trace.cpp
    runtime/src/nvn/nvn_device.cpp
    runtime/src/nvn/nvn_objects.cpp
    runtime/src/nvn/nvn_incarnation.cpp
    runtime/src/nvn/nvn_texture_layout.cpp
    runtime/src/nvn/nvn_program.cpp
    runtime/src/nvn/nvn_queue.cpp
    runtime/src/nvn/nvn_cmd.cpp
    runtime/src/nvn/nvn_state.cpp
    runtime/src/nvn/nvn_format.cpp
    runtime/src/nvn/nvn_enums.cpp
    runtime/src/nvn/nvn_sampler.cpp
    runtime/src/nvn/nvn_sampler_objects.cpp
    runtime/src/nvn/nvn_draw_state.cpp
    runtime/src/nvn/nvn_occlusion.cpp
    runtime/src/nvn/nvn_raster.cpp
    runtime/src/nvn/nvn_worker.cpp
    runtime/src/nvn/nvn_shaders.cpp
    runtime/src/nvn/nvn_spirv_reflect.cpp
    runtime/src/nvn/nvn_tiling.cpp
    runtime/src/nvn/nvn_vk.cpp
    runtime/src/nvn/nvn_gpu_pick.cpp
    runtime/src/nvn/nvn_image.cpp
    runtime/src/nvn/nvn_frames.cpp
    runtime/src/nvn/nvn_dedup.cpp
    runtime/src/nvn/nvn_buffer_cache.cpp
    runtime/src/nvn/nvn_written.cpp
    runtime/src/nvn/nvn_replay.cpp
    runtime/src/nvn/nvn_debug.cpp
    runtime/src/nvn/nvn_binds.cpp
    runtime/src/nvn/nvn_copy.cpp
    runtime/src/nvn/nvn_pipeline.cpp
    runtime/src/nvn/nvn_dummy.cpp
    runtime/src/nvn/nvn_pipeline_cache.cpp
    runtime/src/nvn/nvn_upload.cpp
    runtime/src/nvn/nvn_astc.cpp
    runtime/src/nvn/nvn_spirv_patch.cpp
    runtime/src/nvn/nvn_spirv_clip.cpp
    runtime/src/nvn/nvn_ultrawide.cpp
    runtime/src/nvn/nvn_present.cpp
    runtime/src/nvn/nvn_pipeline_cache.cpp
    runtime/src/nvn/nvn_bc.cpp
    runtime/src/nvn/nvn_draw.cpp
    runtime/src/nvn/nvn_sets.cpp
    runtime/src/nvn/nvn_clears.cpp
    runtime/src/nvn/nvn_mask_clear.cpp
    runtime/src/nvn/nvn_draw_trace.cpp
    runtime/src/vk_bridge.cpp
    runtime/src/vk_swapchain.cpp
    runtime/src/vk_gen.cpp
    runtime/src/vk_present.cpp
)
file(GLOB NX_GAME_SOURCES CONFIGURE_DEPENDS "${NX_GAME_DIR}/*.cpp")
list(APPEND NX_RUNTIME_SOURCES ${NX_GAME_SOURCES})
# The game read in place from the player's NSP/XCI (runtime/src/game_image.cpp): the importer's NCA/RomFS reader.
set(NX_IMPORTER_DIR "${CMAKE_SOURCE_DIR}/android/importer")
list(APPEND NX_RUNTIME_SOURCES runtime/src/game_image.cpp "${NX_IMPORTER_DIR}/nximport.cpp" "${NX_IMPORTER_DIR}/nxcrypto.cpp")
if(WIN32)
    set_source_files_properties("${NX_IMPORTER_DIR}/nximport.cpp" "${NX_IMPORTER_DIR}/nxcrypto.cpp" PROPERTIES
        COMPILE_DEFINITIONS "_CRT_NONSTDC_NO_WARNINGS")
endif()
if(NX_NCE)
    list(APPEND NX_RUNTIME_SOURCES runtime/src/nce/nce.cpp runtime/src/nce/nso.cpp)
endif()

# Vulkan headers (the same registry version tools/gen_vk.py generated from). The loader comes with the GPU driver.
if(DEFINED ENV{VULKAN_SDK})
    set(NX_VULKAN_SDK "$ENV{VULKAN_SDK}" CACHE PATH "Vulkan SDK")
else()
    set(NX_VULKAN_SDK "C:/VulkanSDK/1.4.357.0" CACHE PATH "Vulkan SDK")
endif()

if(ANDROID)
    # NativeActivity app: lib<game>.so, entry android_main (android_native_app_glue).
    set(GLUE "${ANDROID_NDK}/sources/android/native_app_glue")
    add_library(${NX_GAME} SHARED ${NX_RUNTIME_SOURCES} runtime/src/platform_android.cpp
        runtime/src/platform_android_input.cpp runtime/src/platform_android_audio.cpp runtime/src/memguard_android.cpp
        "${GLUE}/android_native_app_glue.c")
    target_include_directories(${NX_GAME} PRIVATE runtime/include runtime/src "${NX_IMPORTER_DIR}" "${NX_GAME_DIR}" "${NX_VULKAN_SDK}/Include" "${GLUE}")
    # Our ANativeActivity_onCreate (platform_android.cpp) runs first, on the UI thread, then calls the glue's.
    set_source_files_properties("${GLUE}/android_native_app_glue.c" PROPERTIES
        COMPILE_DEFINITIONS "ANativeActivity_onCreate=glue_ANativeActivity_onCreate")
    target_link_libraries(${NX_GAME} PRIVATE ${NX_GAME_LIBS} android log aaudio mediandk)
    if(ANDROID_ABI STREQUAL "x86_64")
        target_compile_options(${NX_GAME} PRIVATE -fvisibility=hidden -fno-semantic-interposition -march=x86-64-v2 -ffp-contract=off)
    else()
        target_compile_options(${NX_GAME} PRIVATE -fvisibility=hidden -fno-semantic-interposition -march=armv8-a+crc+crypto)
        # Custom GPU drivers (Turnip): libadrenotools opens a driver .so the user imported, in place of the system Vulkan
        # driver (platform_android.cpp). Its hook libraries (libhook_impl.so and the three *_hook.so) are packed in the
        # APK next to lib<game>.so (android/build_apk.sh) and found through the app's nativeLibraryDir.
        set(BUILD_SHARED_LIBS OFF)
        set(CMAKE_POSITION_INDEPENDENT_CODE ON)
        add_subdirectory(third_party/libadrenotools adrenotools EXCLUDE_FROM_ALL)
        target_link_libraries(${NX_GAME} PRIVATE adrenotools)
        add_dependencies(${NX_GAME} hook_impl main_hook file_redirect_hook gsl_alloc_hook)
        target_compile_definitions(${NX_GAME} PRIVATE NX_CUSTOM_DRIVER=1)
    endif()
    # The glue's ANativeActivity_onCreate must be exported. 16 KB page alignment: Android 15+ devices with 16 KB pages.
    target_link_options(${NX_GAME} PRIVATE -u ANativeActivity_onCreate -Wl,-z,max-page-size=16384)
elseif(APPLE)
    # macOS: SDL3 (window, input, audio) and the Vulkan loader + MoltenVK from Homebrew
    # (brew install sdl3 vulkan-headers vulkan-loader molten-vk).
    find_package(SDL3 REQUIRED CONFIG)
    find_path(NX_VULKAN_INCLUDE vulkan/vulkan.h HINTS /opt/homebrew/include /usr/local/include)
    add_executable(${NX_GAME} ${NX_RUNTIME_SOURCES} runtime/src/platform_mac.cpp runtime/src/memguard_mac.cpp)
    target_include_directories(${NX_GAME} PRIVATE runtime/include runtime/src "${NX_IMPORTER_DIR}" "${NX_GAME_DIR}" "${NX_VULKAN_INCLUDE}")
    target_link_libraries(${NX_GAME} PRIVATE game_main game_sdk SDL3::SDL3)
    target_compile_options(${NX_GAME} PRIVATE -fvisibility=hidden)
    # The executable loads near 0x1_0000_0000, below the guest ranges (0x40_0000_0000 and up). The game runs on its
    # own thread with a 64 MiB stack (platform_mac.cpp), so the main thread's stack size does not matter.
elseif(UNIX)
    # Linux: SDL3 (window, input, audio) and the system Vulkan loader, as on macOS. SDL3 from the distribution or a
    # local build (-DCMAKE_PREFIX_PATH=<its install prefix>).
    find_package(SDL3 REQUIRED CONFIG)
    find_package(Threads REQUIRED)
    find_path(NX_VULKAN_INCLUDE vulkan/vulkan.h HINTS "${NX_VULKAN_SDK}/include" /usr/include /usr/local/include)
    add_executable(${NX_GAME} ${NX_RUNTIME_SOURCES} runtime/src/platform_linux.cpp runtime/src/memguard_linux.cpp)
    target_include_directories(${NX_GAME} PRIVATE runtime/include runtime/src "${NX_IMPORTER_DIR}" "${NX_GAME_DIR}" "${NX_VULKAN_INCLUDE}")
    target_link_libraries(${NX_GAME} PRIVATE game_main game_sdk SDL3::SDL3 Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_options(${NX_GAME} PRIVATE -fvisibility=hidden -march=x86-64-v3 -ffp-contract=off)
    if(NX_OPT3)
        target_compile_options(${NX_GAME} PRIVATE -O3)
    endif()
    if(NX_LTO AND NX_IPO_OK)
        set_target_properties(${NX_GAME} PROPERTIES INTERPROCEDURAL_OPTIMIZATION ON)
    endif()
    # The executable (PIE) loads near 0x55_5555_0000_0000, far above the guest ranges (0x40_0000_0000 and up). The
    # game runs on its own thread with a 64 MiB stack (platform_linux.cpp).

else()
    add_executable(${NX_GAME} ${NX_RUNTIME_SOURCES} runtime/src/platform_win.cpp runtime/src/memguard_win.cpp
        runtime/src/win_menu.cpp)
    target_include_directories(${NX_GAME} PRIVATE runtime/include runtime/src "${NX_IMPORTER_DIR}" "${NX_GAME_DIR}" "${NX_VULKAN_SDK}/Include")
    # XInput and XAudio2 are loaded dynamically (platform_win.cpp), so a missing/old audio or gamepad DLL
    # never prevents the process from starting (audio/pads just fall back to silent/keyboard).
    target_link_libraries(${NX_GAME} PRIVATE game_main game_sdk ole32 psapi ws2_32)
    # The runtime uses the portable C library (getenv, fopen, ...) on every host: no "_s" variants.
    target_compile_definitions(${NX_GAME} PRIVATE _CRT_SECURE_NO_WARNINGS _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
    if(MSVC)
        # Keep host allocations low so the guest ranges (0x40_0000_0000..0x70_0000_0000) are always free; a big
        # main-thread stack (recompiled calls nest deeply); a link map for tools/symbolize.py.
        target_link_options(${NX_GAME} PRIVATE /STACK:67108864 /HIGHENTROPYVA:NO /MAP)
    elseif(WIN32)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            # MinGW GCC 16 can emit 32-byte-aligned YMM stack stores (vmovdqa) even though the Windows x64 ABI
            # only guarantees 16-byte stack alignment; keep the runtime at x86-64-v2 with GCC. Zig/Clang and MSVC
            # keep AVX2 for the runtime and recompiled modules.
            target_compile_options(${NX_GAME} PRIVATE -march=x86-64-v2 -ffp-contract=off)
        else()
            target_compile_options(${NX_GAME} PRIVATE -march=x86_64_v3 -ffp-contract=off)
        endif()
        target_link_options(${NX_GAME} PRIVATE -Wl,--stack,67108864 -Wl,--high-entropy-va)
    endif()
endif()

# libopus (BSD) for hwopus (runtime/src/hle_opus.cpp), when its source is in private/third_party (P4AU's voices and
# music). Without it the decoder gives silence.
set(NX_OPUS_DIR "${CMAKE_SOURCE_DIR}/private/third_party/opus-1.5.2")
if(NOT EXISTS "${NX_OPUS_DIR}/CMakeLists.txt" AND EXISTS "${CMAKE_SOURCE_DIR}/dependencias_windows/opus-1.5.2/CMakeLists.txt")
    set(NX_OPUS_DIR "${CMAKE_SOURCE_DIR}/dependencias_windows/opus-1.5.2")
endif()
if(EXISTS "${NX_OPUS_DIR}/CMakeLists.txt")
    set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
    add_subdirectory("${NX_OPUS_DIR}" "${CMAKE_BINARY_DIR}/opus" EXCLUDE_FROM_ALL)
    target_link_libraries(${NX_GAME} PRIVATE opus)
    target_compile_definitions(${NX_GAME} PRIVATE NX_HAVE_OPUS)
endif()

# FFmpeg (LGPL/GPL) is required for software movie decoding on Linux (H.264/AAC in P4AU's MP4 films).
# The system FFmpeg dev packages provide libavcodec, libavformat, libavutil, libswscale, libswresample.
if(WIN32 AND NOT ANDROID)
    set(NX_FFMPEG_WIN "${CMAKE_SOURCE_DIR}/dependencias_windows/ffmpeg" CACHE PATH "FFmpeg Windows (include/lib/bin)")
    if(NOT EXISTS "${NX_FFMPEG_WIN}/include/libavcodec/avcodec.h")
        set(NX_FFMPEG_WIN "${CMAKE_SOURCE_DIR}/private/third_party/ffmpeg-win64")
    endif()
    if(EXISTS "${NX_FFMPEG_WIN}/include/libavcodec/avcodec.h")
        target_include_directories(${NX_GAME} PRIVATE "${NX_FFMPEG_WIN}/include")
        if(MSVC)
            target_link_libraries(${NX_GAME} PRIVATE
                "${NX_FFMPEG_WIN}/lib/avcodec.lib" "${NX_FFMPEG_WIN}/lib/swscale.lib"
                "${NX_FFMPEG_WIN}/lib/swresample.lib" "${NX_FFMPEG_WIN}/lib/avutil.lib")
        else()
            # Zig/MinGW: pass the import libraries explicitly (Zig's -l search doesn't use lib*.dll.a names).
            target_link_libraries(${NX_GAME} PRIVATE
                "${NX_FFMPEG_WIN}/lib/libavcodec.dll.a" "${NX_FFMPEG_WIN}/lib/libswscale.dll.a"
                "${NX_FFMPEG_WIN}/lib/libswresample.dll.a" "${NX_FFMPEG_WIN}/lib/libavutil.dll.a")
        endif()
        target_compile_definitions(${NX_GAME} PRIVATE NX_HAVE_FFMPEG)
        message(STATUS "FFmpeg Windows found: ${NX_FFMPEG_WIN}")
    else()
        message(WARNING "FFmpeg Windows not found in ${NX_FFMPEG_WIN}: movies will be black/silent")
    endif()
elseif(UNIX AND NOT ANDROID)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG QUIET libavcodec libavformat libavutil libswscale libswresample)
    if(NOT FFMPEG_FOUND)
        message(FATAL_ERROR
            "FFmpeg development libraries not found (libavcodec, libavformat, libavutil, libswscale, libswresample). "
            "Debian/Ubuntu: sudo apt install libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev. "
            "Arch: sudo pacman -S ffmpeg. Fedora: sudo dnf install ffmpeg-free-devel (or ffmpeg-devel from RPM Fusion). "
            "Or run: bash tools/setup_linux.sh --system")
    endif()
    # FFmpeg libraries need correct link order to resolve circular deps:
    # avformat -> avcodec -> avutil, swresample -> avutil
    # swscale -> avutil
    target_link_libraries(${NX_GAME} PRIVATE
        avformat avcodec swscale swresample avutil
        avcodec avutil swresample avutil
    )
    target_include_directories(${NX_GAME} PRIVATE ${FFMPEG_INCLUDE_DIRS})
    target_compile_definitions(${NX_GAME} PRIVATE NX_HAVE_FFMPEG)
    message(STATUS "FFmpeg found: avformat avcodec swscale swresample avutil")
endif()

# P4AU import on the phone (games/p4au/import, ImportActivity)
if(ANDROID AND (NX_GAME STREQUAL "p4au" OR NX_GAME STREQUAL "p4auimport"))
    add_library(p4auimport SHARED games/p4au/import/p4au_import_jni.cpp games/p4au/import/p4au_shaders.cpp
        "${NX_IMPORTER_DIR}/nximport.cpp" "${NX_IMPORTER_DIR}/nxcrypto.cpp")
    target_include_directories(p4auimport PRIVATE "${NX_IMPORTER_DIR}" games/p4au/import runtime/include)
    target_compile_options(p4auimport PRIVATE -O2 -fvisibility=hidden -march=armv8-a+crypto)
    target_link_libraries(p4auimport PRIVATE log dl)
    target_link_options(p4auimport PRIVATE -Wl,-z,max-page-size=16384)
endif()

if(NX_RELEASE)
    target_compile_definitions(${NX_GAME} PRIVATE NX_RELEASE)
endif()
if(NX_NCE)
    target_compile_definitions(${NX_GAME} PRIVATE NX_NCE=1)
endif()
if(NX_DIAGNOSTICS)
    target_compile_definitions(${NX_GAME} PRIVATE NX_DIAGNOSTICS=1)
    message(STATUS "NX_DIAGNOSTICS: unified diagnostics enabled")
endif()