cmake_minimum_required(VERSION 3.20)
project(ciderbus VERSION 1.6.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(IDEVICE_BUILD_TESTS  "Build unit and integration test suite" ON)
option(IDEVICE_BUILD_SHARED "Build shared library / Windows DLL"    ON)
option(IDEVICE_USE_LIBUSB   "Link against libusb-1.0 when available" ON)
option(IDEVICE_USE_OPENSSL  "Link against OpenSSL on POSIX when available" ON)

find_package(Threads REQUIRED)

set(IDEVICE_HAS_LIBUSB FALSE)
if(IDEVICE_USE_LIBUSB AND NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBUSB QUIET IMPORTED_TARGET libusb-1.0)
        if(LIBUSB_FOUND)
            set(IDEVICE_HAS_LIBUSB TRUE)
        endif()
    endif()
endif()

set(IDEVICE_HAS_OPENSSL FALSE)
if(IDEVICE_USE_OPENSSL AND NOT WIN32 AND NOT CMAKE_CROSSCOMPILING)
    find_package(OpenSSL QUIET)
    if(OpenSSL_FOUND)
        set(IDEVICE_HAS_OPENSSL TRUE)
    endif()
endif()

# Windows XP SP3 (5.01 x86) / Windows XP x64 (5.02 x64) PE subsystem flags for MinGW
set(IDEVICE_WINXP_EXE_FLAGS "")
set(IDEVICE_WINXP_GUI_FLAGS "")
set(IDEVICE_WINXP_DLL_FLAGS "")
if(MINGW)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(IDEVICE_WINXP_EXE_FLAGS
            -static -Wl,--subsystem,console:5.01
            -Wl,--major-os-version,5 -Wl,--minor-os-version,1)
        set(IDEVICE_WINXP_GUI_FLAGS
            -static -Wl,--subsystem,windows:5.01
            -Wl,--major-os-version,5 -Wl,--minor-os-version,1)
        set(IDEVICE_WINXP_DLL_FLAGS
            -static
            -Wl,--major-os-version,5 -Wl,--minor-os-version,1
            -Wl,--major-subsystem-version,5 -Wl,--minor-subsystem-version,1)
    else()
        set(IDEVICE_WINXP_EXE_FLAGS
            -static -Wl,--subsystem,console:5.02
            -Wl,--major-os-version,5 -Wl,--minor-os-version,2)
        set(IDEVICE_WINXP_GUI_FLAGS
            -static -Wl,--subsystem,windows:5.02
            -Wl,--major-os-version,5 -Wl,--minor-os-version,2)
        set(IDEVICE_WINXP_DLL_FLAGS
            -static
            -Wl,--major-os-version,5 -Wl,--minor-os-version,2
            -Wl,--major-subsystem-version,5 -Wl,--minor-subsystem-version,2)
    endif()
    add_library(idevice_winxp_compat OBJECT src/compat/winxp_compat.c)
    target_compile_definitions(idevice_winxp_compat PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
endif()

set(IDEVICE_CORE_SOURCES
    src/transport/libusb_transport.cpp
    src/transport/win_ioctl_transport.cpp
    src/transport/mock_transport.cpp
    src/protocol/plist.cpp
    src/protocol/usbmux_usb.cpp
    src/protocol/pcap_writer.cpp
    src/protocol/tls_session.cpp
    src/protocol/lockdown.cpp
    src/protocol/afc.cpp
    src/protocol/media_sync.cpp
    src/protocol/ipsw_restore.cpp
    src/protocol/itunes_admin.cpp
    src/protocol/battery_analytics.cpp
    src/protocol/explorer_bridge.cpp
    src/protocol/backup_vault.cpp
    src/protocol/fleet_and_tools.cpp
    src/protocol/tether_and_updater.cpp
    src/protocol/verification_report.cpp
    src/protocol/springboard_and_accessibility.cpp
    src/protocol/toolbox_utilities.cpp
    src/protocol/smart_flash_and_advanced.cpp
    src/protocol/mobilebackup2.cpp
    src/protocol/house_arrest.cpp
    src/protocol/screenshotr.cpp
    src/protocol/crash_report.cpp
    src/protocol/dev_tools.cpp
    src/protocol/profiles_and_gps.cpp
    src/protocol/syslog_relay.cpp
    src/protocol/diagnostics.cpp
    src/protocol/install_proxy.cpp
    src/protocol/recovery.cpp
    src/protocol/dfu.cpp
    src/daemon/hotplug.cpp
    src/daemon/mdns_discovery.cpp
    src/daemon/port_proxy.cpp
    src/daemon/mux_daemon.cpp
    src/api/idevice_driver.cpp
    src/api/idevice_c_api.cpp
)

add_library(idevice_driver STATIC ${IDEVICE_CORE_SOURCES})

target_include_directories(idevice_driver
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(IDEVICE_HAS_LIBUSB)
    target_compile_definitions(idevice_driver PRIVATE IDEVICE_HAVE_LIBUSB=1)
    target_link_libraries(idevice_driver PRIVATE PkgConfig::LIBUSB)
endif()

if(IDEVICE_HAS_OPENSSL)
    target_compile_definitions(idevice_driver PRIVATE IDEVICE_HAVE_OPENSSL=1)
    target_link_libraries(idevice_driver PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()

target_link_libraries(idevice_driver
    PUBLIC
        Threads::Threads
    PRIVATE
        $<$<BOOL:${WIN32}>:setupapi;ws2_32;secur32;crypt32;advapi32>
)

if(WIN32)
    target_compile_definitions(idevice_driver PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(idevice_driver PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(IDEVICE_BUILD_SHARED)
    if(MINGW)
        add_library(idevice_driver_shared SHARED ${IDEVICE_CORE_SOURCES} resources/ciderbus_dll.rc $<TARGET_OBJECTS:idevice_winxp_compat>)
    elseif(WIN32)
        add_library(idevice_driver_shared SHARED ${IDEVICE_CORE_SOURCES} resources/ciderbus_dll.rc)
    else()
        add_library(idevice_driver_shared SHARED ${IDEVICE_CORE_SOURCES})
    endif()
    set_target_properties(idevice_driver_shared PROPERTIES
        OUTPUT_NAME "idevice_driver"
        PREFIX ""
    )
    target_compile_definitions(idevice_driver_shared PRIVATE IDEVICE_SHARED_BUILD=1)
    target_include_directories(idevice_driver_shared
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    if(IDEVICE_HAS_LIBUSB)
        target_compile_definitions(idevice_driver_shared PRIVATE IDEVICE_HAVE_LIBUSB=1)
        target_link_libraries(idevice_driver_shared PRIVATE PkgConfig::LIBUSB)
    endif()
    if(IDEVICE_HAS_OPENSSL)
        target_compile_definitions(idevice_driver_shared PRIVATE IDEVICE_HAVE_OPENSSL=1)
        target_link_libraries(idevice_driver_shared PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    endif()
    target_link_libraries(idevice_driver_shared
        PUBLIC
            Threads::Threads
        PRIVATE
            $<$<BOOL:${WIN32}>:setupapi;ws2_32;secur32;crypt32;advapi32>
    )
    if(WIN32)
        target_compile_definitions(idevice_driver_shared PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
    endif()
    if(MINGW)
        target_link_options(idevice_driver_shared PRIVATE ${IDEVICE_WINXP_DLL_FLAGS})
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(idevice_driver_shared PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# CLI / Daemon / Windows SCM Service
if(MINGW)
    add_executable(idevice-usbmuxd src/daemon/main.cpp resources/ciderbus_cli.rc $<TARGET_OBJECTS:idevice_winxp_compat>)
elseif(WIN32)
    add_executable(idevice-usbmuxd src/daemon/main.cpp resources/ciderbus_cli.rc)
else()
    add_executable(idevice-usbmuxd src/daemon/main.cpp)
endif()
target_include_directories(idevice-usbmuxd PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(idevice-usbmuxd PRIVATE idevice_driver $<$<BOOL:${WIN32}>:advapi32;shell32;secur32;crypt32;ws2_32>)
if(WIN32)
    target_compile_definitions(idevice-usbmuxd PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
endif()
if(MINGW)
    target_link_options(idevice-usbmuxd PRIVATE ${IDEVICE_WINXP_EXE_FLAGS})
endif()

# Native Windows XP SP3 - Windows 11 Win32 Tabbed GUI & Explorer Shell Namespace Extension v3
if(WIN32)
    if(MINGW)
        add_executable(CiderBusGUI WIN32 src/gui/ciderbus_gui.cpp resources/ciderbus_gui.rc $<TARGET_OBJECTS:idevice_winxp_compat>)
        target_link_options(CiderBusGUI PRIVATE ${IDEVICE_WINXP_GUI_FLAGS})
    else()
        add_executable(CiderBusGUI WIN32 src/gui/ciderbus_gui.cpp resources/ciderbus_gui.rc)
    endif()
    target_include_directories(CiderBusGUI PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(CiderBusGUI PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
    target_link_libraries(CiderBusGUI PRIVATE
        idevice_driver comctl32 comdlg32 shell32 user32 gdi32 advapi32 ws2_32 secur32 crypt32
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(CiderBusGUI PRIVATE -Wall -Wextra)
    endif()

    if(MINGW)
        add_library(CiderBusShell SHARED
            src/shell/ciderbus_shell.cpp
            src/shell/ciderbus_shell.def
            resources/ciderbus_shell.rc
            $<TARGET_OBJECTS:idevice_winxp_compat>)
        target_link_options(CiderBusShell PRIVATE ${IDEVICE_WINXP_DLL_FLAGS} -Wl,--kill-at -Wl,--enable-stdcall-fixup)
    else()
        add_library(CiderBusShell SHARED
            src/shell/ciderbus_shell.cpp
            src/shell/ciderbus_shell.def
            resources/ciderbus_shell.rc)
    endif()
    set_target_properties(CiderBusShell PROPERTIES
        OUTPUT_NAME "CiderBusShell"
        PREFIX ""
    )
    target_include_directories(CiderBusShell PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_definitions(CiderBusShell PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
    target_link_libraries(CiderBusShell PRIVATE
        idevice_driver ole32 uuid shell32 comdlg32 user32 gdi32 advapi32 setupapi ws2_32 secur32 crypt32
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(CiderBusShell PRIVATE -Wall -Wextra)
    endif()
endif()

if(IDEVICE_BUILD_TESTS)
    enable_testing()

    function(idevice_add_test name)
        if(MINGW)
            add_executable(${name} ${ARGN} $<TARGET_OBJECTS:idevice_winxp_compat>)
        else()
            add_executable(${name} ${ARGN})
        endif()
        target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_link_libraries(${name} PRIVATE idevice_driver $<$<BOOL:${WIN32}>:ws2_32;secur32;crypt32>)
        if(WIN32)
            target_compile_definitions(${name} PRIVATE _WIN32_WINNT=0x0501 WINVER=0x0501)
        endif()
        if(MINGW)
            target_link_options(${name} PRIVATE ${IDEVICE_WINXP_EXE_FLAGS})
        endif()
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
        endif()
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    idevice_add_test(test_usb_ids_and_serial tests/test_usb_ids_and_serial.cpp)
    idevice_add_test(test_usbmux_usb         tests/test_usbmux_usb.cpp)
    idevice_add_test(test_recovery_dfu       tests/test_recovery_dfu.cpp)
    idevice_add_test(test_daemon_and_c_api   tests/test_daemon_and_c_api.cpp)
    idevice_add_test(test_v11_features       tests/test_v11_features.cpp)
    idevice_add_test(test_v11_fixes          tests/test_v11_fixes.cpp)
    idevice_add_test(test_v12_features       tests/test_v12_features.cpp)
    idevice_add_test(test_v13_features       tests/test_v13_features.cpp)
    idevice_add_test(test_v14_features       tests/test_v14_features.cpp)
    idevice_add_test(test_v15_features       tests/test_v15_features.cpp)
    idevice_add_test(test_v16_features       tests/test_v16_features.cpp)

    if(WIN32)
        idevice_add_test(test_shell_namespace tests/test_shell_namespace.cpp)
        target_link_libraries(test_shell_namespace PRIVATE ole32 uuid shell32 gdi32)
    endif()

    # Pure C11 ABI & header compatibility test
    if(MINGW)
        add_executable(test_c11_header tests/test_c11_header.c $<TARGET_OBJECTS:idevice_winxp_compat>)
    else()
        add_executable(test_c11_header tests/test_c11_header.c)
    endif()
    target_link_libraries(test_c11_header PRIVATE idevice_driver)
    if(MINGW)
        target_link_options(test_c11_header PRIVATE ${IDEVICE_WINXP_EXE_FLAGS})
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(test_c11_header PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    endif()
    add_test(NAME test_c11_header COMMAND test_c11_header)

    # Verify Windows KMDF C11 driver sources compile cleanly with WDK shims on non-Windows hosts
    if(NOT WIN32 AND NOT CMAKE_CROSSCOMPILING AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        add_test(
            NAME test_kmdf_c11_syntax
            COMMAND ${CMAKE_C_COMPILER}
                -std=c11 -Wall -Wextra -Werror -Wno-multichar -fsyntax-only
                -I${CMAKE_CURRENT_SOURCE_DIR}/include
                -I${CMAKE_CURRENT_SOURCE_DIR}/driver/windows/syntax_check
                ${CMAKE_CURRENT_SOURCE_DIR}/driver/windows/driver.c
                ${CMAKE_CURRENT_SOURCE_DIR}/driver/windows/device.c
                ${CMAKE_CURRENT_SOURCE_DIR}/driver/windows/io.c
        )
    endif()
endif()
