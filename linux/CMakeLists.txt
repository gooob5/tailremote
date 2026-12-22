cmake_minimum_required(VERSION 3.20)
project(TailRemoteLinux LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

# Reuse shared pure-C11 TailRTC with system OpenSSL 3
set(TAILRTC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TAILRTC_CRYPTO_BACKEND "openssl" CACHE STRING "" FORCE)
set(TAILRTC_DTLS_SERVER_ONLY ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../tailrtc" "${CMAKE_CURRENT_BINARY_DIR}/tailrtc")

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3)
# GNOME/Mutter + desktop-portal backends (Ubuntu GNOME / KDE) talk D-Bus via sd-bus.
option(TAILREMOTE_ENABLE_GNOME "Build GNOME (Mutter) and portal desktop backends" ON)
pkg_check_modules(LIBSYSTEMD QUIET IMPORTED_TARGET libsystemd)
set(TR_HAS_GNOME OFF)
if(TAILREMOTE_ENABLE_GNOME AND LIBSYSTEMD_FOUND AND PIPEWIRE_FOUND)
  set(TR_HAS_GNOME ON)
endif()
# Software H.264 fallback: compile against OpenH264 headers, dlopen at runtime.
option(TAILREMOTE_ENABLE_X11 "Build the X11 (XShm/XTest/RandR) desktop backend" ON)
set(TR_HAS_X11 OFF)
if(TAILREMOTE_ENABLE_X11)
  pkg_check_modules(X11DEPS QUIET IMPORTED_TARGET x11 xext xtst xrandr xfixes xdamage)
  if(X11DEPS_FOUND)
    set(TR_HAS_X11 ON)
  endif()
endif()
message(STATUS "TailRemote: X11 backend=${TR_HAS_X11}")
option(TAILREMOTE_ENABLE_OPENH264 "Build OpenH264 software encoder fallback" ON)
set(TR_HAS_OPENH264 OFF)
if(TAILREMOTE_ENABLE_OPENH264)
  pkg_check_modules(OPENH264 QUIET openh264)
  find_path(OPENH264_INCLUDE_DIR wels/codec_api.h HINTS ${OPENH264_INCLUDE_DIRS})
  find_library(OPENH264_LIBRARY NAMES openh264 HINTS ${OPENH264_LIBRARY_DIRS})
  if(OPENH264_INCLUDE_DIR AND OPENH264_LIBRARY)
    set(TR_HAS_OPENH264 ON)
    set(TR_OPENH264_SONAME "libopenh264.so.7")
    find_program(TR_READELF NAMES readelf)
    if(TR_READELF)
      execute_process(COMMAND ${TR_READELF} -d ${OPENH264_LIBRARY}
                      OUTPUT_VARIABLE _oh_dyn ERROR_QUIET)
      string(REGEX MATCH "Library soname: \\[([^]]+)\\]" _oh_m "${_oh_dyn}")
      if(CMAKE_MATCH_1)
        set(TR_OPENH264_SONAME "${CMAKE_MATCH_1}")
      endif()
    endif()
  endif()
endif()
message(STATUS "TailRemote: OpenH264 software encoder=${TR_HAS_OPENH264} ${TR_OPENH264_SONAME}")
message(STATUS "TailRemote: PipeWire=${PIPEWIRE_FOUND} GNOME (Mutter D-Bus) backend=${TR_HAS_GNOME}")

set(TR_WL_GENERATED_HDRS "")
set(TR_WL_GENERATED_SRCS "")

function(tr_add_wayland_protocol XML_PATH NAME)
  set(_hdr "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-client-protocol.h")
  set(_src "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-protocol.c")
  add_custom_command(
    OUTPUT "${_hdr}"
    COMMAND ${WAYLAND_SCANNER} client-header "${XML_PATH}" "${_hdr}"
    DEPENDS "${XML_PATH}"
    COMMENT "Generating ${NAME}-client-protocol.h"
  )
  add_custom_command(
    OUTPUT "${_src}"
    COMMAND ${WAYLAND_SCANNER} private-code "${XML_PATH}" "${_src}"
    DEPENDS "${XML_PATH}"
    COMMENT "Generating ${NAME}-protocol.c"
  )
  list(APPEND TR_WL_GENERATED_HDRS "${_hdr}")
  list(APPEND TR_WL_GENERATED_SRCS "${_src}")
  set(TR_WL_GENERATED_HDRS "${TR_WL_GENERATED_HDRS}" PARENT_SCOPE)
  set(TR_WL_GENERATED_SRCS "${TR_WL_GENERATED_SRCS}" PARENT_SCOPE)
endfunction()

tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml" "wlr-screencopy-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml" "linux-dmabuf-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml" "wlr-virtual-pointer-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml" "wlr-layer-shell-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/virtual-keyboard-unstable-v1.xml" "virtual-keyboard-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml" "idle-inhibit-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml" "xdg-shell")

set(TR_SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../shared")

add_library(tailopus STATIC
  "${TR_SHARED_DIR}/TailOpus.c"
)
target_include_directories(tailopus PUBLIC
  "${TR_SHARED_DIR}"
)
target_compile_options(tailopus PRIVATE
  $<$<CONFIG:Release>:-Os>
  $<$<NOT:$<CONFIG:Release>>:-O2>
  -ffunction-sections -fdata-sections
  $<$<CONFIG:Release>:-fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)

add_library(tailhttp STATIC
  src/tailhttp/tailhttp.c
  src/tailhttp/tailhttp_request.c
  src/tailhttp/tailhttp_response.c
)
target_include_directories(tailhttp
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
  PRIVATE "${TR_SHARED_DIR}"
)
target_compile_definitions(tailhttp PRIVATE _GNU_SOURCE)
target_compile_options(tailhttp PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:-Os -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_options(tailhttp INTERFACE
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(tailhttp PRIVATE pthread)

set(TR_WOL_SOURCES
  src/wol/tr_wol.c
  src/wol/tr_wol_cache.c
  src/wol/tr_wol_relay.c
)

set(TR_LINUX_SOURCES
  src/tr_json.c
  src/tr_proc.c
  src/tr_settings.c
  src/tr_tailscale.c
  src/transfer/tr_transfer.c
  src/transfer/tr_transfer_clipboard.c
  ${TR_WOL_SOURCES}
  src/host/tr_host.c
  src/host/tr_host_http.c
  src/host/tr_host_status.c
  src/host/tr_host_media.c
  src/host/tr_host_offer.c
  src/host/tr_host_sessions.c
  src/host/tr_host_transfer.c
  src/host/tr_update.c
  src/capture/tr_capture_hypr.c
  src/capture/tr_capture_displays.c
  src/capture/tr_capture_wayland.c
  src/encoder/tr_encoder_nvenc.c
  src/encoder/tr_encoder_nvenc_probe.c
  src/encoder/tr_encoder_vaapi.c
  src/encoder/tr_vaapi_device.c
  src/encoder/tr_vaapi_upload.c
  src/encoder/tr_vaapi_bitstream.c
  src/encoder/tr_vaapi_buffers.c
  src/encoder/tr_encoder.c
  src/encoder/tr_encoder_openh264.c
  src/encoder/tr_sw_convert.c
  src/tr_input_wayland.c
  src/tr_input_keyboard.c
  src/input/tr_input_xkb.c
  src/input/tr_input_hypr.c
  src/tr_clipboard_wayland.c
  src/tr_wayland_dnd.c
  src/tr_wayland_dnd_protocol.c
  src/tr_drop_target_hypr.c
  src/tr_drop_target_geometry.c
  src/tr_audio_pipewire.c
  src/capture/tr_pw_video.c
  src/capture/tr_capture_gnome.c
  src/gnome/tr_mutter.c
  src/gnome/tr_mutter_layout.c
  src/gnome/tr_clipboard_gnome.c
  src/input/tr_input_gnome.c
  src/input/tr_gamepad.c
  src/input/tr_padmix.c
  src/input/tr_steamdeck.c
  src/host/tr_steam.c
  src/host/tr_rec.c
  src/capture/tr_game_window.c
  src/host/tr_mic.c
  src/portal/tr_portal.c
  src/capture/tr_capture_portal.c
  src/input/tr_input_portal.c
  src/tr_desktop.c
  src/tr_inhibit.c
  src/gnome/tr_gnome_util.c
  src/tr_autostart.c
  src/tr_user_dirs.c
  src/host/tr_clipwatch.c
  src/host/tr_clipwatch_util.c
  src/x11/tr_x11.c
  src/x11/tr_x11_util.c
  src/x11/tr_clipboard_x11.c
  src/capture/tr_capture_x11.c
  src/input/tr_input_x11.c
  src/tr_omarchy.c
  src/panel/tr_panel_state.c
  src/panel/tr_panel_peers.c
  src/panel/tr_panel_runtime.c
  src/panel/tr_panel_layout.c
  src/panel/tr_panel_draw.c
  src/panel/tr_panel_render.c
  src/panel/tr_panel_actions.c
  src/panel/tr_panel_browser.c
  src/panel/tr_panel_peer_actions.c
  src/panel/tr_panel_events.c
  src/panel/tr_panel_wayland.c
  "${TR_SHARED_DIR}/MiniQr.c"
  src/main.c
  src/cmd_copy.c
  ${TR_WL_GENERATED_SRCS}
  ${TR_WL_GENERATED_HDRS}
)

add_executable(tailremote ${TR_LINUX_SOURCES})
target_include_directories(tailremote PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${TR_SHARED_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
)
if(NOT DEFINED TAILREMOTE_VERSION)
  set(TAILREMOTE_VERSION "2.0.0")
endif()
target_compile_definitions(tailremote PRIVATE
  TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
  TAILREMOTE_HAS_VAAPI=1
  _GNU_SOURCE
)
target_compile_options(tailremote PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:-Os -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
set_source_files_properties(${TR_WL_GENERATED_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")

target_link_options(tailremote PRIVATE
  $<$<CONFIG:Release>:-Wl,--gc-sections -Wl,--as-needed -Wl,--build-id=none>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(tailremote PRIVATE
  tailrtc
  tailopus
  tailhttp
  PkgConfig::WAYLAND_CLIENT
  dl
  pthread
  m
)
if(PIPEWIRE_FOUND)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::PIPEWIRE)
endif()
if(TR_HAS_X11)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_X11=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::X11DEPS)
endif()
if(TR_HAS_OPENH264)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_OPENH264=1
    TAILREMOTE_OPENH264_SONAME="${TR_OPENH264_SONAME}")
  target_include_directories(tailremote PRIVATE "${OPENH264_INCLUDE_DIR}")
endif()
if(TR_HAS_GNOME)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_GNOME=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::LIBSYSTEMD)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(test_transfer_pacer tests/test_transfer_pacer.c)
  add_test(NAME test_transfer_pacer COMMAND test_transfer_pacer)

  add_executable(test_capture_fit tests/test_capture_fit.c)
  target_compile_definitions(test_capture_fit PRIVATE _GNU_SOURCE)
  target_compile_options(test_capture_fit PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_capture_fit COMMAND test_capture_fit)

  add_executable(test_input_keymap tests/test_input_keymap.c)
  target_include_directories(test_input_keymap PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_compile_options(test_input_keymap PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_input_keymap COMMAND test_input_keymap)

  add_executable(test_input_xkb
    tests/test_input_xkb.c
    src/input/tr_input_xkb.c
    src/input/tr_input_hypr.c
    src/tr_json.c
  )
  target_include_directories(test_input_xkb PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_input_xkb PRIVATE _GNU_SOURCE)
  target_compile_options(test_input_xkb PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_input_xkb PRIVATE dl)
  add_test(NAME test_input_xkb COMMAND test_input_xkb)

  add_executable(test_proc
    tests/test_proc.c
    src/tr_proc.c
  )
  target_include_directories(test_proc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_compile_definitions(test_proc PRIVATE _GNU_SOURCE)
  target_compile_options(test_proc PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_proc COMMAND test_proc)

  add_executable(test_update_check
    tests/test_update_check.c
    src/host/tr_update.c
    src/panel/tr_panel_layout.c
    src/tr_json.c
    src/tr_proc.c
  )
  target_include_directories(test_update_check PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
  )
  target_compile_definitions(test_update_check PRIVATE _GNU_SOURCE)
  target_compile_options(test_update_check PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
  target_link_libraries(test_update_check PRIVATE OpenSSL::Crypto pthread m)
  add_test(NAME test_update_check COMMAND test_update_check)
  # Same tests for a build whose updates come from a fork's releases.
  add_executable(test_update_check_fork
    tests/test_update_check.c src/host/tr_update.c src/panel/tr_panel_layout.c src/tr_json.c src/tr_proc.c)
  target_include_directories(test_update_check_fork PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/src" "${TR_SHARED_DIR}")
  target_compile_definitions(test_update_check_fork PRIVATE _GNU_SOURCE
    TR_UPDATE_FORK=1 TR_UPDATE_REPO="example-owner/tailremote")
  target_compile_options(test_update_check_fork PRIVATE -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>)
  target_link_libraries(test_update_check_fork PRIVATE OpenSSL::Crypto pthread m)
  add_test(NAME test_update_check_fork COMMAND test_update_check_fork)

  add_executable(test_panel_browser
    tests/test_panel_browser.c
    src/panel/tr_panel_browser.c
  )
  target_include_directories(test_panel_browser PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_panel_browser PRIVATE _GNU_SOURCE)
  target_compile_options(test_panel_browser PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_panel_browser COMMAND test_panel_browser)

  add_executable(test_wol
    tests/test_wol.c
    ${TR_WOL_SOURCES}
    src/tr_settings.c
    src/tr_json.c
  )
  target_include_directories(test_wol PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_wol PRIVATE _GNU_SOURCE)
  target_compile_options(test_wol PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_wol PRIVATE dl)
  add_test(NAME test_wol COMMAND test_wol)

  add_executable(tailhttp_test_host
    tests/tailhttp_test_host.c
    src/tr_json.c
  )
  target_include_directories(tailhttp_test_host PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(tailhttp_test_host PRIVATE _GNU_SOURCE)
  target_compile_options(tailhttp_test_host PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(tailhttp_test_host PRIVATE
    tailhttp
    pthread
  )

  add_executable(test_tailhttp_guards
    tests/test_tailhttp_guards.c
    src/tr_json.c
  )
  target_include_directories(test_tailhttp_guards PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
  )
  target_compile_definitions(test_tailhttp_guards PRIVATE _GNU_SOURCE)
  target_compile_options(test_tailhttp_guards PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_tailhttp_guards PRIVATE
    tailhttp
    pthread
  )
  add_test(NAME test_tailhttp_guards COMMAND test_tailhttp_guards)

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME test_tailhttp_contract
      COMMAND ${Python3_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/../tests/linux/test_tailhttp_contract.py"
        --host $<TARGET_FILE:tailhttp_test_host>
    )
  endif()
endif()

# ---- Ubuntu / GNOME backend tests ----
if(BUILD_TESTING)
  add_executable(test_ubuntu_units
    tests/test_ubuntu_units.c
    src/gnome/tr_mutter_layout.c
    src/input/tr_gamepad.c
    src/input/tr_padmix.c
    src/input/tr_steamdeck.c
    src/host/tr_steam.c
  src/host/tr_rec.c
    src/tr_proc.c
  src/capture/tr_game_window.c
  src/host/tr_mic.c
    src/tr_user_dirs.c
    src/host/tr_clipwatch_util.c
    src/gnome/tr_gnome_util.c
    src/portal/tr_portal.c
    src/x11/tr_x11_util.c
    src/encoder/tr_sw_convert.c
  )
  target_include_directories(test_ubuntu_units PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_ubuntu_units PRIVATE _GNU_SOURCE)
  target_compile_options(test_ubuntu_units PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_ubuntu_units PRIVATE m)
  add_test(NAME test_ubuntu_units COMMAND test_ubuntu_units)
  find_program(TR_PYTHON3 python3)
  if(TR_PYTHON3)
    add_test(NAME test_profiles COMMAND ${TR_PYTHON3} "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_profiles.py")
    add_test(NAME test_trrec COMMAND ${TR_PYTHON3} "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_trrec.py")
    set_tests_properties(test_profiles test_trrec PROPERTIES LABELS "unit")
  endif()
  set_tests_properties(test_ubuntu_units PROPERTIES LABELS "ubuntu;unit")

  if(TR_HAS_OPENH264)
    add_executable(test_openh264_roundtrip
      tests/test_openh264_roundtrip.c
      src/encoder/tr_encoder_openh264.c
      src/encoder/tr_sw_convert.c
    )
    target_include_directories(test_openh264_roundtrip PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      "${OPENH264_INCLUDE_DIR}"
    )
    target_compile_definitions(test_openh264_roundtrip PRIVATE _GNU_SOURCE
      TAILREMOTE_HAS_OPENH264=1 TAILREMOTE_OPENH264_SONAME="${TR_OPENH264_SONAME}")
    target_compile_options(test_openh264_roundtrip PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(test_openh264_roundtrip PRIVATE ${CMAKE_DL_LIBS} pthread m)
    add_test(NAME test_openh264_roundtrip COMMAND test_openh264_roundtrip)
    # Benchmark (not registered with ctest): tests/ubuntu/perf docs.
    add_executable(bench_openh264 tests/bench_openh264.c src/encoder/tr_encoder_openh264.c src/encoder/tr_sw_convert.c)
    target_include_directories(bench_openh264 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src" "${OPENH264_INCLUDE_DIR}")
    target_compile_definitions(bench_openh264 PRIVATE _GNU_SOURCE
      TAILREMOTE_HAS_OPENH264=1 TAILREMOTE_OPENH264_SONAME="${TR_OPENH264_SONAME}")
    target_link_libraries(bench_openh264 PRIVATE ${CMAKE_DL_LIBS} pthread m)
    set_tests_properties(test_openh264_roundtrip PROPERTIES LABELS "ubuntu;unit" SKIP_RETURN_CODE 77
      FAIL_REGULAR_EXPRESSION "\\[OpenH264\\][^\n]*Error")
  endif()
endif()
if(BUILD_TESTING AND TR_HAS_GNOME)
  add_executable(test_gnome_live
    tests/test_gnome_live.c
    src/gnome/tr_mutter.c
    src/gnome/tr_mutter_layout.c
    src/tr_settings.c
    src/tr_json.c
    src/gnome/tr_gnome_util.c
    src/capture/tr_pw_video.c
  )
  target_include_directories(test_gnome_live PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_gnome_live PRIVATE _GNU_SOURCE
    TAILREMOTE_HAS_PIPEWIRE=1 TAILREMOTE_HAS_GNOME=1)
  target_compile_options(test_gnome_live PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(test_gnome_live PRIVATE PkgConfig::PIPEWIRE PkgConfig::LIBSYSTEMD pthread m)
  # Skips (77) outside GNOME; run under tests/ubuntu/run-in-gnome-headless.sh for coverage.
  add_test(NAME test_gnome_live COMMAND test_gnome_live)
  set_tests_properties(test_gnome_live PROPERTIES SKIP_RETURN_CODE 77 LABELS "ubuntu;live")
endif()

# ---- Install rules (used by the Ubuntu .deb; the Arch PKGBUILD installs by hand) ----
set(TAILREMOTE_PACKAGE_FORMAT "arch" CACHE STRING "Package format for in-app update commands: arch or deb")
set(TAILREMOTE_DEB_RELEASE "" CACHE STRING "Ubuntu release a .deb is built for (e.g. 24.04); selects its update manifest entry")
set(TAILREMOTE_UPDATE_REPO "" CACHE STRING "owner/repo whose GitHub releases in-app updates come from (empty: upstream)")
if(TAILREMOTE_UPDATE_REPO AND NOT TAILREMOTE_UPDATE_REPO STREQUAL "LewisOrton/tailremote")
  if(NOT TAILREMOTE_UPDATE_REPO MATCHES "^[A-Za-z0-9-]+/[A-Za-z0-9._-]+$")
    message(FATAL_ERROR "TAILREMOTE_UPDATE_REPO must be owner/repo, got '${TAILREMOTE_UPDATE_REPO}'")
  endif()
  target_compile_definitions(tailremote PRIVATE TR_UPDATE_FORK=1 TR_UPDATE_REPO="${TAILREMOTE_UPDATE_REPO}")
endif()
if(TAILREMOTE_PACKAGE_FORMAT STREQUAL "deb")
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_PACKAGE_DEB=1)
  if(TAILREMOTE_DEB_RELEASE MATCHES "^[0-9]+\\.[0-9]+$")
    target_compile_definitions(tailremote PRIVATE TAILREMOTE_DEB_RELEASE="${TAILREMOTE_DEB_RELEASE}")
  endif()
endif()
option(TAILREMOTE_INSTALL "Install the tailremote binary via cmake --install" OFF)
if(TAILREMOTE_INSTALL)
  include(GNUInstallDirs)
  install(TARGETS tailremote RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
