cmake_minimum_required(VERSION 3.21)
project(falcon_studio VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

enable_testing()

include(FetchContent)

set(FALCON_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(FALCON_DEPS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps" CACHE PATH "Prebuilt Windows dependency root")

if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# ---------------------------------------------------------------------------
# 1. External Dependencies (vcpkg / system / Windows studio/.deps fallback)
# ---------------------------------------------------------------------------

# --- SDL3 ---
find_package(SDL3 CONFIG QUIET PATHS "${FALCON_DEPS_DIR}/sdl3" "${FALCON_DEPS_DIR}/sdl3/cmake")
if(NOT TARGET SDL3::SDL3)
    message(FATAL_ERROR "SDL3 not found. Run studio/scripts/fetch_win_deps.ps1 on Windows or install libsdl3-dev on Linux.")
endif()

# --- nlohmann_json ---
find_package(nlohmann_json 3.11 QUIET)
if(NOT TARGET nlohmann_json::nlohmann_json)
    FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG        v3.11.3
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

# --- Dear ImGui (docking/master v1.91.9b) ---
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.9b
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(imgui_sdl3 STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp"
)
target_include_directories(imgui_sdl3 PUBLIC
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends"
)
target_link_libraries(imgui_sdl3 PUBLIC SDL3::SDL3)

# --- libusb-1.0 ---
if(WIN32 AND EXISTS "${FALCON_DEPS_DIR}/libusb/libusb/libusb.h")
    set(_libusb_dir "${FALCON_DEPS_DIR}/libusb")
    configure_file("${_libusb_dir}/libusb/libusb.h"
                   "${CMAKE_CURRENT_BINARY_DIR}/generated_inc/libusb-1.0/libusb.h" COPYONLY)
    add_library(falcon_libusb STATIC
        "${_libusb_dir}/libusb/core.c"
        "${_libusb_dir}/libusb/descriptor.c"
        "${_libusb_dir}/libusb/hotplug.c"
        "${_libusb_dir}/libusb/io.c"
        "${_libusb_dir}/libusb/strerror.c"
        "${_libusb_dir}/libusb/sync.c"
        "${_libusb_dir}/libusb/os/events_windows.c"
        "${_libusb_dir}/libusb/os/threads_windows.c"
        "${_libusb_dir}/libusb/os/windows_common.c"
        "${_libusb_dir}/libusb/os/windows_usbdk.c"
        "${_libusb_dir}/libusb/os/windows_winusb.c"
    )
    target_include_directories(falcon_libusb PRIVATE
        "${_libusb_dir}/msvc"
        "${_libusb_dir}/libusb/os"
    )
    target_include_directories(falcon_libusb PUBLIC
        "${_libusb_dir}/libusb"
        "${CMAKE_CURRENT_BINARY_DIR}/generated_inc"
    )
    target_compile_definitions(falcon_libusb PRIVATE HAVE_CONFIG_H=1 _TIMESPEC_DEFINED=1)
    target_link_libraries(falcon_libusb PUBLIC setupapi advapi32 user32)
    if(MSVC)
        target_compile_options(falcon_libusb PRIVATE /W0)
    endif()
    add_library(Falcon::libusb ALIAS falcon_libusb)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
    add_library(Falcon::libusb ALIAS PkgConfig::LIBUSB)
endif()

# --- FFmpeg (libavcodec, libavformat, libavutil, libswscale) ---
if(WIN32 AND EXISTS "${FALCON_DEPS_DIR}/ffmpeg/include/libavcodec/avcodec.h")
    set(_ff_root "${FALCON_DEPS_DIR}/ffmpeg")
    add_library(falcon_ffmpeg INTERFACE)
    target_include_directories(falcon_ffmpeg INTERFACE "${_ff_root}/include")
    target_link_libraries(falcon_ffmpeg INTERFACE
        "${_ff_root}/lib/avcodec.lib"
        "${_ff_root}/lib/avformat.lib"
        "${_ff_root}/lib/avutil.lib"
        "${_ff_root}/lib/swscale.lib"
        "${_ff_root}/lib/swresample.lib"
    )
    file(GLOB FALCON_FFMPEG_DLLS "${_ff_root}/bin/*.dll")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
        libavcodec libavformat libavutil libswscale libswresample)
    add_library(falcon_ffmpeg INTERFACE)
    target_link_libraries(falcon_ffmpeg INTERFACE PkgConfig::FFMPEG)
endif()

# ---------------------------------------------------------------------------
# 2. Internal Static Libraries (Zero edits to third_party/)
# ---------------------------------------------------------------------------

# --- libs/falcon-link ---
add_library(falcon_link STATIC
    "${FALCON_ROOT}/libs/falcon-link/src/crc16.c"
    "${FALCON_ROOT}/libs/falcon-link/src/rs_gf256.c"
    "${FALCON_ROOT}/libs/falcon-link/src/falcon_link.c"
)
target_include_directories(falcon_link PUBLIC
    "${FALCON_ROOT}/libs/falcon-link/include"
)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(falcon_link PUBLIC Threads::Threads)
endif()

# --- third_party/libsalvage ---
add_library(falcon_salvage STATIC
    "${FALCON_ROOT}/third_party/libsalvage/src/flexfec.c"
    "${FALCON_ROOT}/third_party/libsalvage/src/depay.c"
    "${FALCON_ROOT}/third_party/libsalvage/src/bits.c"
    "${FALCON_ROOT}/third_party/libsalvage/src/retarget.c"
    "${FALCON_ROOT}/third_party/libsalvage/src/salvage.c"
)
target_include_directories(falcon_salvage PUBLIC
    "${FALCON_ROOT}/third_party/libsalvage/include"
    "${FALCON_ROOT}/third_party/libsalvage/src"
)
if(MSVC)
    target_compile_options(falcon_salvage PRIVATE /W2)
endif()

# --- third_party/devourer (Jaguar1 + 8814 + Jaguar2 + Jaguar3) ---
set(_dvr "${FALCON_ROOT}/third_party/devourer")
add_library(falcon_devourer STATIC
    "${_dvr}/src/HalmacCfgParam.cpp"
    "${_dvr}/src/ParsedRadioPacket.cpp"
    "${_dvr}/src/Radiotap.c"
    "${_dvr}/src/RadiotapBuilder.cpp"
    "${_dvr}/src/RtlAdapter.cpp"
    "${_dvr}/src/UsbTransport.cpp"
    "${_dvr}/src/UsbDeviceLock.cpp"
    "${_dvr}/src/UsbOpen.cpp"
    "${_dvr}/src/TxMode.cpp"
    "${_dvr}/src/TxPower.cpp"
    "${_dvr}/src/LinkHealth.cpp"
    "${_dvr}/src/chanmig/ChannelScore.cpp"
    "${_dvr}/src/chanmig/MigGate.cpp"
    "${_dvr}/src/sensing/SenseWindow.cpp"
    "${_dvr}/src/SignalStop.cpp"
    "${_dvr}/src/WiFiDriver.cpp"
    "${_dvr}/src/LaCapture.cpp"
    "${_dvr}/src/PhyTableLoader.cpp"
    # Jaguar1 (RTL8812AU / RTL8812AU-VS 0bda:881a / RTL8811AU / RTL8821AU)
    "${_dvr}/hal/hal8812a_fw.c"
    "${_dvr}/hal/hal8821a_fw.c"
    "${_dvr}/hal/Hal8812PwrSeq.c"
    "${_dvr}/hal/Hal8821APwrSeq.c"
    "${_dvr}/hal/Hal8812a_TxPwrTrack.cpp"
    "${_dvr}/src/jaguar1/RtlJaguarDevice.cpp"
    "${_dvr}/src/jaguar1/HalModule.cpp"
    "${_dvr}/src/jaguar1/RadioManagementModule.cpp"
    "${_dvr}/src/jaguar1/EepromManager.cpp"
    "${_dvr}/src/jaguar1/FirmwareManager.cpp"
    "${_dvr}/src/jaguar1/Iqk8812a.cpp"
    "${_dvr}/src/jaguar1/PhydmWatchdog.cpp"
    "${_dvr}/src/jaguar1/PowerTracking8812a.cpp"
    "${_dvr}/src/jaguar1/FrameParser.cpp"
    "${_dvr}/src/jaguar1/BbDbgportReader.cpp"
    # 8814AU
    "${_dvr}/hal/hal8814a_fw.c"
    "${_dvr}/hal/Hal8814PwrSeq.c"
    "${_dvr}/hal/phydm/rtl8814a/Hal8814_PhyTables.c"
    "${_dvr}/src/jaguar1/Iqk8814a.cpp"
    # Jaguar2 (8822BU / 8821CU)
    "${_dvr}/src/jaguar2/RtlJaguar2Device.cpp"
    "${_dvr}/src/jaguar2/HalJaguar2.cpp"
    "${_dvr}/src/jaguar2/HalmacJaguar2Fw.cpp"
    "${_dvr}/src/jaguar2/HalmacJaguar2MacInit.cpp"
    "${_dvr}/src/jaguar2/Phy8822bTables.cpp"
    "${_dvr}/src/jaguar2/Halrf8822b.cpp"
    "${_dvr}/hal/hal8822b_fw.c"
    "${_dvr}/hal/phydm/rtl8822b/Hal8822b_PhyTables.c"
    "${_dvr}/src/jaguar2/Phy8821cTables.cpp"
    "${_dvr}/src/jaguar2/Halrf8821c.cpp"
    "${_dvr}/hal/hal8821c_fw.c"
    "${_dvr}/hal/phydm/rtl8821c/Hal8821c_PhyTables.c"
    # Jaguar3 (8822CU / 8812EU 0bda:881a / 8822EU)
    "${_dvr}/src/jaguar3/RtlJaguar3Device.cpp"
    "${_dvr}/src/jaguar3/HalJaguar3.cpp"
    "${_dvr}/src/jaguar3/HalmacJaguar3Fw.cpp"
    "${_dvr}/src/jaguar3/HalmacJaguar3MacInit.cpp"
    "${_dvr}/src/jaguar3/RadioManagementJaguar3.cpp"
    "${_dvr}/src/jaguar3/PhydmRuntimeJaguar3.cpp"
    "${_dvr}/src/jaguar3/PhyTableLoaderJaguar3.cpp"
    "${_dvr}/src/jaguar3/Phy8822cTables.cpp"
    "${_dvr}/src/jaguar3/Halrf8822c.cpp"
    "${_dvr}/hal/hal8822c_fw.c"
    "${_dvr}/hal/phydm/rtl8822c/Hal8822c_PhyTables.c"
    "${_dvr}/hal/phydm/rtl8822c/Hal8822c_IqkNctl.c"
    "${_dvr}/hal/hal8822e_fw.c"
    "${_dvr}/hal/phydm/rtl8822e/Hal8822e_PhyTables.c"
    "${_dvr}/src/jaguar3/Phy8822eTables.cpp"
    "${_dvr}/src/jaguar3/Halrf8822e.cpp"
)
target_include_directories(falcon_devourer PUBLIC
    "${_dvr}/hal"
    "${_dvr}/hal/phydm/rtl8814a"
    "${_dvr}/hal/phydm/rtl8822c"
    "${_dvr}/hal/phydm/rtl8822e"
    "${_dvr}/hal/phydm/rtl8822b"
    "${_dvr}/hal/phydm/rtl8821c"
    "${_dvr}/src"
)
target_compile_definitions(falcon_devourer PUBLIC
    DEVOURER_HAVE_JAGUAR1=1
    DEVOURER_HAVE_8814=1
    DEVOURER_HAVE_JAGUAR2=1
    DEVOURER_HAVE_JAGUAR2_8822B=1
    DEVOURER_HAVE_JAGUAR2_8821C=1
    DEVOURER_HAVE_JAGUAR3=1
    DEVOURER_HAVE_JAGUAR3_8822C=1
    DEVOURER_HAVE_JAGUAR3_8822E=1
    DEVOURER_LOG_MAX_LEVEL=DEVOURER_LL_INFO
)
target_link_libraries(falcon_devourer PUBLIC Falcon::libusb)
if(MSVC)
    target_compile_options(falcon_devourer PRIVATE /W0 /bigobj)
else()
    target_compile_options(falcon_devourer PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# 3. Falcon Studio Core Library
# ---------------------------------------------------------------------------
add_library(falcon_studio_core STATIC
    src/util/ring_log.cpp
    src/util/sha256.cpp
    src/util/http_client.cpp
    src/util/falcon_cfg.cpp
    src/radio/usb_probe.cpp
    src/radio/radio_rx.cpp
    src/radio/spectrum_sweep.cpp
    src/video/rx_pipeline.cpp
    src/video/g3_bridge.cpp
    src/video/salvage_bridge.cpp
    src/video/video_decoder.cpp
    src/video/dvr_recorder.cpp
    src/sim/sim_loopback.cpp
    src/vtx/vtx_client.cpp
    src/vtx/ota_flasher.cpp
    src/vtx/sd_recovery.cpp
    src/osd/msp_osd.cpp
)
target_include_directories(falcon_studio_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_definitions(falcon_studio_core PUBLIC
    FALCON_STUDIO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(falcon_studio_core PUBLIC
    falcon_link
    falcon_salvage
    falcon_devourer
    Falcon::libusb
    falcon_ffmpeg
    nlohmann_json::nlohmann_json
    SDL3::SDL3
)
if(WIN32)
    target_link_libraries(falcon_studio_core PUBLIC ws2_32 iphlpapi shell32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(falcon_studio_core PUBLIC Threads::Threads)
endif()
if(MSVC)
    target_compile_options(falcon_studio_core PRIVATE /W4 /WX- /utf-8)
else()
    target_compile_options(falcon_studio_core PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# 4. Falcon Studio Desktop Executable
# ---------------------------------------------------------------------------
add_executable(falcon-studio
    src/main.cpp
    src/ui/theme.cpp
    src/ui/prefs.cpp
    src/ui/icons.cpp
    src/ui/widgets.cpp
    src/ui/splash.cpp
    src/ui/toasts.cpp
    src/ui/modals.cpp
    src/ui/ui_shell.cpp
    src/ui/view_home.cpp
    src/ui/view_air_unit.cpp
    src/ui/view_live.cpp
    src/ui/view_advanced.cpp
    src/ui/view_flash.cpp
    src/ui/view_settings.cpp
)
target_link_libraries(falcon-studio PRIVATE
    falcon_studio_core
    imgui_sdl3
)
if(MSVC)
    target_compile_options(falcon-studio PRIVATE /W4 /utf-8)
endif()
if(WIN32)
    target_link_libraries(falcon-studio PRIVATE gdiplus)
endif()

# Copy assets and Windows runtime DLLs next to the executable
add_custom_command(TARGET falcon-studio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:falcon-studio>/assets"
)
if(WIN32)
    add_custom_command(TARGET falcon-studio POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL3::SDL3>
            "$<TARGET_FILE_DIR:falcon-studio>"
    )
    if(FALCON_FFMPEG_DLLS)
        add_custom_command(TARGET falcon-studio POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${FALCON_FFMPEG_DLLS}
                "$<TARGET_FILE_DIR:falcon-studio>"
        )
    endif()
endif()

# ---------------------------------------------------------------------------
# 5. Unit & Pipeline Verification Tests
# ---------------------------------------------------------------------------
add_executable(falcon_studio_tests
    tests/test_studio_core.cpp
)
target_link_libraries(falcon_studio_tests PRIVATE falcon_studio_core)
if(WIN32)
    add_custom_command(TARGET falcon_studio_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL3::SDL3>
            "$<TARGET_FILE_DIR:falcon_studio_tests>"
    )
    if(FALCON_FFMPEG_DLLS)
        add_custom_command(TARGET falcon_studio_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${FALCON_FFMPEG_DLLS}
                "$<TARGET_FILE_DIR:falcon_studio_tests>"
        )
    endif()
endif()
add_test(NAME falcon_studio_tests COMMAND falcon_studio_tests)
