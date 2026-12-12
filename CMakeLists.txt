cmake_minimum_required(VERSION 3.20)
project(audio_engine_core VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)


# Compiler warnings and optimizations
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -O3)
elseif (MSVC)
    add_compile_options(/utf-8 /bigobj /O2)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00)
endif()

option(AUDIO_CORE_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(AUDIO_CORE_ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(AUDIO_CORE_RUN_TESTS_POST_BUILD "Automatically run audio_tests post-build" OFF)

if (AUDIO_CORE_ENABLE_ASAN AND AUDIO_CORE_ENABLE_TSAN)
    message(FATAL_ERROR "AUDIO_CORE_ENABLE_ASAN and AUDIO_CORE_ENABLE_TSAN cannot be enabled simultaneously.")
endif()

if (AUDIO_CORE_ENABLE_ASAN)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=address,undefined)
    endif()
elseif (AUDIO_CORE_ENABLE_TSAN)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=thread)
    endif()
endif()

# Embedded Wasm3 Runtime Library
set(WASM3_SOURCES
    third_party/wasm3/source/m3_api_libc.c
    third_party/wasm3/source/m3_bind.c
    third_party/wasm3/source/m3_code.c
    third_party/wasm3/source/m3_compile.c
    third_party/wasm3/source/m3_core.c
    third_party/wasm3/source/m3_env.c
    third_party/wasm3/source/m3_exec.c
    third_party/wasm3/source/m3_function.c
    third_party/wasm3/source/m3_info.c
    third_party/wasm3/source/m3_module.c
    third_party/wasm3/source/m3_parse.c
    third_party/wasm3/source/m3_validate.c
)
add_library(wasm3_core STATIC ${WASM3_SOURCES})
target_include_directories(wasm3_core PUBLIC third_party/wasm3/source)
target_compile_definitions(wasm3_core PUBLIC d_m3HasGasMetering=1)
if (MSVC)
    target_compile_options(wasm3_core PRIVATE /w /Zc:preprocessor) # Suppress warnings & support variadic macros in vendored C library
else()
    target_compile_options(wasm3_core PRIVATE -w) # Suppress warnings in vendored C library
endif()

# PipeWire Integration (prefer system pkg-config on Ubuntu/Debian/ARM64, fallback to vendored third_party/pipewire)
find_package(PkgConfig QUIET)
if (PKG_CONFIG_FOUND)
    pkg_check_modules(SYS_PIPEWIRE QUIET libpipewire-0.3)
endif()

find_library(SYS_PIPEWIRE_RUNTIME_LIB NAMES pipewire-0.3 libpipewire-0.3.so.0)

if (SYS_PIPEWIRE_FOUND)
    set(PIPEWIRE_INCLUDE_DIRS ${SYS_PIPEWIRE_INCLUDE_DIRS})
    set(PIPEWIRE_LIB ${SYS_PIPEWIRE_LIBRARIES})
    set(HAS_PIPEWIRE_DEPS TRUE)
elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/lib64/libpipewire-0.3.so")
    set(PIPEWIRE_INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/include/pipewire-0.3
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/include/spa-0.2
    )
    set(PIPEWIRE_LIB
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/lib64/libpipewire-0.3.so
    )
    set(HAS_PIPEWIRE_DEPS TRUE)
elseif (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/include/pipewire-0.3/pipewire/pipewire.h" AND SYS_PIPEWIRE_RUNTIME_LIB)
    set(PIPEWIRE_INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/include/pipewire-0.3
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pipewire/usr/include/spa-0.2
    )
    set(PIPEWIRE_LIB ${SYS_PIPEWIRE_RUNTIME_LIB})
    set(HAS_PIPEWIRE_DEPS TRUE)
else()
    set(HAS_PIPEWIRE_DEPS FALSE)
endif()

# Ableton Link Integration
set(LINK_INCLUDE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/link/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/link/modules/asio-standalone/asio/include
)

# Core Audio Engine Library
add_library(audio_core STATIC
    src/engine.cpp
    src/wasm_host.cpp
    src/audio_file_loader.cpp
    backends/desktop/desktop_backend.cpp
    backends/android/aaudio_backend.cpp
)

target_include_directories(audio_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/wasm3/source>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/link/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/link/modules/asio-standalone/asio/include>
    $<INSTALL_INTERFACE:include>
)
if (HAS_PIPEWIRE_DEPS)
    target_include_directories(audio_core PUBLIC ${PIPEWIRE_INCLUDE_DIRS})
endif()

if (APPLE)
    target_compile_definitions(audio_core PUBLIC LINK_PLATFORM_MACOSX=1)
elseif (WIN32)
    target_compile_definitions(audio_core PUBLIC LINK_PLATFORM_WINDOWS=1)
else()
    target_compile_definitions(audio_core PUBLIC LINK_PLATFORM_LINUX=1)
endif()
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(audio_core PUBLIC -Wno-multichar)
endif()

find_package(Threads REQUIRED)

# RTKit / systemd D-Bus Integration for Linux Real-Time Scheduling
if (UNIX AND NOT APPLE AND NOT ANDROID)
    if (PKG_CONFIG_FOUND)
        pkg_check_modules(LIBSYSTEMD QUIET libsystemd)
    endif()

    if (LIBSYSTEMD_FOUND)
        target_link_libraries(audio_core PUBLIC ${LIBSYSTEMD_LIBRARIES})
        target_include_directories(audio_core PUBLIC ${LIBSYSTEMD_INCLUDE_DIRS})
        target_compile_definitions(audio_core PUBLIC AUDIO_CORE_HAS_SYSTEMD=1)
    else()
        find_library(SYSTEMD_LIB systemd)
        if (SYSTEMD_LIB)
            target_link_libraries(audio_core PUBLIC ${SYSTEMD_LIB})
            target_compile_definitions(audio_core PUBLIC AUDIO_CORE_HAS_SYSTEMD=1)
        endif()
    endif()
endif()

# Platform Audio Driver Options
if (UNIX AND NOT APPLE AND NOT ANDROID AND HAS_PIPEWIRE_DEPS)
    option(AUDIO_CORE_ENABLE_PIPEWIRE "Enable Linux PipeWire pro-audio backend" ON)
else()
    option(AUDIO_CORE_ENABLE_PIPEWIRE "Enable Linux PipeWire pro-audio backend" OFF)
endif()

# Dependencies (threads, math, dl, wasm3)
target_link_libraries(audio_core PUBLIC
    wasm3_core
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
if (NOT WIN32)
    target_link_libraries(audio_core PUBLIC m)
else()
    target_link_libraries(audio_core PUBLIC winmm ole32 uuid ws2_32 iphlpapi)
endif()
if (UNIX AND NOT APPLE AND NOT ANDROID)
    target_link_libraries(audio_core PUBLIC atomic)
endif()
if (APPLE)
    target_link_libraries(audio_core PUBLIC
        "-framework CoreFoundation"
        "-framework CoreAudio"
        "-framework AudioToolbox"
    )
endif()

if (AUDIO_CORE_ENABLE_PIPEWIRE AND HAS_PIPEWIRE_DEPS)
    target_sources(audio_core PRIVATE backends/pipewire/pipewire_backend.cpp)
    target_link_libraries(audio_core PUBLIC ${PIPEWIRE_LIB})
    target_compile_definitions(audio_core PUBLIC AUDIO_CORE_HAS_PIPEWIRE=1)
endif()

if (ANDROID)
    target_sources(audio_core PRIVATE android/jni/aethel_audio_jni.cpp)
    target_link_libraries(audio_core PUBLIC aaudio log)
    target_compile_definitions(audio_core PUBLIC AUDIO_CORE_HAS_AAUDIO=1)
endif()

# Test Suite Executable & Automated Verification Harness
enable_testing()

# Cross-Platform Real-Time Safety, Allocation Trap & TSan Stress Suite
add_executable(rt_safety_tests
    tests/test_rt_safety.cpp
)
target_link_libraries(rt_safety_tests PRIVATE audio_core)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rt_safety_tests PRIVATE -UNDEBUG)
endif()
if (NOT AUDIO_CORE_ENABLE_ASAN AND NOT AUDIO_CORE_ENABLE_TSAN AND NOT MSVC)
    target_compile_definitions(rt_safety_tests PRIVATE AUDIO_CORE_ENABLE_ALLOC_TRAP=1)
endif()
add_test(NAME RealTimeSafetyTests COMMAND rt_safety_tests)

# Interactive CLI Synth Executable
add_executable(cli_synth
    examples/cli_synth.cpp
)
target_link_libraries(cli_synth PRIVATE audio_core)

# A/B Summing Shootout & Audio Renderer
add_executable(ab_summing_shootout
    examples/ab_summing_shootout.cpp
)
target_link_libraries(ab_summing_shootout PRIVATE audio_core)

# Automated Golden Master Checksum Tool & Generator
add_executable(golden_master_tool
    examples/golden_master_tool.cpp
)
target_link_libraries(golden_master_tool PRIVATE audio_core)
add_test(NAME GoldenMasterVerify COMMAND golden_master_tool --verify)

# Reproducible DSP Throughput & RT Callback Jitter Benchmark
add_executable(dsp_benchmark
    examples/dsp_benchmark.cpp
)
target_link_libraries(dsp_benchmark PRIVATE audio_core)

# Cross-Platform Modular Test Suites
add_executable(test_dsp_core
    tests/test_dsp_core.cpp
)
target_link_libraries(test_dsp_core PRIVATE audio_core)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_dsp_core PRIVATE -UNDEBUG)
endif()
add_test(NAME DspCoreTests COMMAND test_dsp_core)

add_executable(test_mixer_engine
    tests/test_mixer_engine.cpp
)
target_link_libraries(test_mixer_engine PRIVATE audio_core)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_mixer_engine PRIVATE -UNDEBUG)
endif()
add_test(NAME MixerEngineTests COMMAND test_mixer_engine)

add_executable(test_sampling_wsola
    tests/test_sampling_wsola.cpp
)
target_link_libraries(test_sampling_wsola PRIVATE audio_core)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_sampling_wsola PRIVATE -UNDEBUG)
endif()
add_test(NAME SamplingWsolaTests COMMAND test_sampling_wsola)

if (UNIX AND NOT ANDROID)
    # Standalone WebMixer Daemon & Remote WebSocket Bridge
    add_executable(webmixer_daemon
        examples/webmixer_daemon.cpp
    )
    target_link_libraries(webmixer_daemon PRIVATE audio_core)
endif()

if (UNIX AND NOT APPLE AND NOT ANDROID)
    add_executable(test_sequencer_midi
        tests/test_sequencer_midi.cpp
    )
    target_link_libraries(test_sequencer_midi PRIVATE audio_core)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(test_sequencer_midi PRIVATE -UNDEBUG)
    endif()
    add_test(NAME SequencerMidiTests COMMAND test_sequencer_midi)

    add_executable(test_network_platform
        tests/test_network_platform.cpp
    )
    target_link_libraries(test_network_platform PRIVATE audio_core)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(test_network_platform PRIVATE -UNDEBUG)
    endif()
    add_test(NAME NetworkPlatformTests COMMAND test_network_platform)

    if (AUDIO_CORE_RUN_TESTS_POST_BUILD)
        add_custom_target(run_all_audio_tests ALL
            COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
            DEPENDS rt_safety_tests golden_master_tool test_dsp_core test_mixer_engine test_sampling_wsola test_sequencer_midi test_network_platform
            COMMENT "Running audio-engine-core modular CTest suites..."
        )
    endif()

    if (AUDIO_CORE_ENABLE_PIPEWIRE AND HAS_PIPEWIRE_DEPS)
        # Standalone PipeWire Desk Daemon
        add_executable(pipewire_desk_daemon
            examples/pipewire_desk_daemon.cpp
        )
        target_link_libraries(pipewire_desk_daemon PRIVATE audio_core)
    endif()

    # Standalone PTPv2 Boundary Clock / Master Sync Daemon
    add_executable(ptp_boundary_daemon
        examples/ptp_boundary_daemon.cpp
    )
    target_link_libraries(ptp_boundary_daemon PRIVATE audio_core)

    # ALSA Hardware Loopback & Real-Time Engine Stress Benchmark
    add_executable(alsa_hardware_stress_bench
        examples/alsa_hardware_stress_bench.cpp
    )
    target_link_libraries(alsa_hardware_stress_bench PRIVATE audio_core)
endif()

# ============================================================================
# Dear ImGui & Desktop UI Workstations (Cross-Platform: Linux, macOS, Windows)
# ============================================================================
option(AUDIO_CORE_BUILD_GUI "Build Dear ImGui desktop UI apps (aethel_groove / aethel_desk)" ON)
option(AUDIO_CORE_FETCH_GLFW "Fetch GLFW 3.4 automatically when not found on system (used for Windows releases)" OFF)

if (AUDIO_CORE_BUILD_GUI AND NOT ANDROID)
    find_package(OpenGL QUIET)
    find_package(glfw3 QUIET)

    if (NOT glfw3_FOUND AND AUDIO_CORE_FETCH_GLFW)
        include(FetchContent)
        set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
        set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(
            glfw
            GIT_REPOSITORY https://github.com/glfw/glfw.git
            GIT_TAG 3.4
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(glfw)
        set(glfw3_FOUND TRUE)
    endif()

    if (OpenGL_FOUND AND glfw3_FOUND)
        set(IMGUI_SOURCES
            third_party/imgui/imgui.cpp
            third_party/imgui/imgui_draw.cpp
            third_party/imgui/imgui_tables.cpp
            third_party/imgui/imgui_widgets.cpp
            third_party/imgui/backends/imgui_impl_glfw.cpp
            third_party/imgui/backends/imgui_impl_opengl3.cpp
        )
        add_library(imgui_core STATIC ${IMGUI_SOURCES})
        target_include_directories(imgui_core PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends
        )
        target_link_libraries(imgui_core PUBLIC
            glfw
            OpenGL::GL
        )

        # Focused Dual-Perspective Groovebox (FL Channel Rack <-> Renoise Tracker) — Cross-Platform!
        add_executable(aethel_groove
            examples/aethel_groove/main.cpp
        )
        target_include_directories(aethel_groove PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/aethel_groove
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends
        )
        target_link_libraries(aethel_groove PRIVATE
            audio_core
            imgui_core
            glfw
            OpenGL::GL
        )
        find_package(ZLIB QUIET)
        if (ZLIB_FOUND)
            target_link_libraries(aethel_groove PRIVATE ZLIB::ZLIB)
            target_compile_definitions(aethel_groove PRIVATE AETHEL_HAS_ZLIB=1)
        endif()
        if (UNIX AND NOT APPLE)
            find_library(ALSA_SEQ_LIB NAMES asound)
            if (ALSA_SEQ_LIB)
                target_link_libraries(aethel_groove PRIVATE ${ALSA_SEQ_LIB})
                target_compile_definitions(aethel_groove PRIVATE AETHEL_HAS_ALSA_SEQ=1)
            endif()
        endif()
        if (WIN32)
            set_target_properties(aethel_groove PROPERTIES
                OUTPUT_NAME "AethelGroove"
                WIN32_EXECUTABLE TRUE
            )
            if (MSVC)
                target_link_options(aethel_groove PRIVATE "/ENTRY:mainCRTStartup" "/STACK:8388608")
            endif()
        endif()

        # Full Linux Desk Workstation Executable
        if (UNIX AND NOT APPLE)
            add_executable(aethel_desk
                examples/aethel_desk.cpp
            )
            target_include_directories(aethel_desk PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends
            )
            target_link_libraries(aethel_desk PRIVATE
                audio_core
                imgui_core
                glfw
                OpenGL::GL
            )
        endif()
    else()
        message(STATUS "OpenGL or GLFW3 not found: skipping desktop GUI targets (aethel_groove / aethel_desk); headless/WebMixer targets enabled.")
    endif()
endif()

# ============================================================================
# Standalone Audio Plugins (CLAP & optional VST3 via clap-wrapper)
# ============================================================================
option(AUDIO_CORE_BUILD_CLAP_PLUGIN "Build native Aethel Liquid ODE CLAP plugin" ON)
option(BUILD_STANDALONE_PLUGINS "Build Standalone Audio Plugins (CLAP & VST3)" ON)

if (AUDIO_CORE_BUILD_CLAP_PLUGIN OR BUILD_STANDALONE_PLUGINS)
    if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap-wrapper/CMakeLists.txt" AND
        EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap/include/clap/clap.h" AND
        EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vst3sdk/CMakeLists.txt")
        set(AETHEL_HAS_CLAP_WRAPPER TRUE)
        set(CLAP_WRAPPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(CLAP_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap" CACHE PATH "" FORCE)
        set(VST3_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vst3sdk" CACHE PATH "" FORCE)
        set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES FALSE CACHE BOOL "" FORCE)
        set(CLAP_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap/include")
        add_subdirectory(third_party/clap-wrapper third_party/clap-wrapper-build EXCLUDE_FROM_ALL)
        add_subdirectory(plugins/aethel_liquid_ode)
    elseif (AUDIO_CORE_BUILD_CLAP_PLUGIN)
        set(AETHEL_HAS_CLAP_WRAPPER FALSE)
        if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap/include/clap/clap.h")
            set(CLAP_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/clap/include")
        else()
            include(FetchContent)
            FetchContent_Declare(
                clap_sdk
                GIT_REPOSITORY https://github.com/free-audio/clap.git
                GIT_TAG 1.2.2
                GIT_SHALLOW TRUE
            )
            FetchContent_Populate(clap_sdk)
            set(CLAP_INCLUDE_DIR "${clap_sdk_SOURCE_DIR}/include")
        endif()
        add_subdirectory(plugins/aethel_liquid_ode)
    endif()
endif()




