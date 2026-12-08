# Radio clock, Linux desktop port (C11, raylib + libmpv + libcurl).
#
#   cmake -B build -DCMAKE_BUILD_TYPE=Release
#   cmake --build build -j
#   cmake --install build --prefix ~/.local     # same layout as `make install`
#   cmake --build build --target uninstall
#
# System raylib is used when pkg-config finds it. -DRAYLIB_LOCAL=ON forces the
# vendored raylib 5.5 into third_party/, the same as `make RAYLIB=local`.
# If pkg-config has no raylib, the vendored copy is used automatically.

cmake_minimum_required(VERSION 3.16)
project(radio-clock-native C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(WIN32)
  set(CMAKE_C_EXTENSIONS ON)
else()
  set(CMAKE_C_EXTENSIONS OFF)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
# Makefile default is CFLAGS ?= -O2 -g (no -DNDEBUG).
set(CMAKE_C_FLAGS_RELEASE "-O2 -g" CACHE STRING "Release C flags (match Makefile)" FORCE)

if(WIN32)
  find_path(MPV_INCLUDE_DIR mpv/client.h REQUIRED)
  find_library(MPV_LIBRARY NAMES mpv REQUIRED)
  find_package(Freetype REQUIRED)
  find_package(CURL REQUIRED)
elseif(APPLE)
  find_package(PkgConfig REQUIRED)
  find_path(MPV_INCLUDE_DIR mpv/client.h REQUIRED)
  find_library(MPV_LIBRARY NAMES mpv REQUIRED)
  pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
  find_package(CURL REQUIRED)
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(MPV REQUIRED IMPORTED_TARGET mpv)
  pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
  pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
  pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
endif()

option(RAYLIB_LOCAL "Force the vendored raylib 5.5 even if pkg-config finds one (make RAYLIB=local)" OFF)
set(DATA "" CACHE PATH "If set at install time, write data_dir into ~/.config/radioclock/config.ini (make install DATA=)")

set(RAYLIB_VER 5.5)
set(TP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
set(RL_SRC_DIR "${TP_DIR}/raylib-${RAYLIB_VER}/src")
set(RL_A "${RL_SRC_DIR}/libraylib.a")
set(RL_TGZ "${TP_DIR}/raylib-${RAYLIB_VER}.tar.gz")
set(RL_URL "https://github.com/raysan5/raylib/archive/refs/tags/${RAYLIB_VER}.tar.gz")

set(USE_VENDORED_RAYLIB OFF)
if(NOT RAYLIB_LOCAL)
  if(WIN32)
    find_path(RAYLIB_INCLUDE_DIR raylib.h)
    find_library(RAYLIB_LIBRARY NAMES raylib)
    if(RAYLIB_INCLUDE_DIR AND RAYLIB_LIBRARY)
      set(RAYLIB_FOUND TRUE)
    endif()
  else()
    pkg_check_modules(RAYLIB IMPORTED_TARGET raylib)
  endif()
endif()
if(RAYLIB_LOCAL OR NOT RAYLIB_FOUND)
  set(USE_VENDORED_RAYLIB ON)
endif()

if(USE_VENDORED_RAYLIB)
  if(NOT EXISTS "${RL_SRC_DIR}/raylib.h")
    if(NOT EXISTS "${RL_TGZ}")
      message(STATUS "Downloading raylib ${RAYLIB_VER}")
      file(MAKE_DIRECTORY "${TP_DIR}")
      file(DOWNLOAD "${RL_URL}" "${RL_TGZ}" TLS_VERIFY ON SHOW_PROGRESS STATUS _dl)
      list(GET _dl 0 _dl_code)
      if(NOT _dl_code EQUAL 0)
        list(GET _dl 1 _dl_msg)
        file(REMOVE "${RL_TGZ}")
        message(FATAL_ERROR "Failed to download raylib ${RAYLIB_VER}: ${_dl_msg}")
      endif()
    endif()
    message(STATUS "Extracting ${RL_TGZ}")
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E tar xzf "${RL_TGZ}"
      WORKING_DIRECTORY "${TP_DIR}"
      RESULT_VARIABLE _tar_r)
    if(NOT _tar_r EQUAL 0 OR NOT EXISTS "${RL_SRC_DIR}/raylib.h")
      message(FATAL_ERROR "Failed to extract raylib ${RAYLIB_VER}")
    endif()
  endif()

  find_program(RADIOCLOCK_MAKE NAMES gmake make REQUIRED)
  add_custom_command(
    OUTPUT "${RL_A}"
    COMMAND ${RADIOCLOCK_MAKE} PLATFORM=PLATFORM_DESKTOP RAYLIB_LIBTYPE=STATIC
    WORKING_DIRECTORY "${RL_SRC_DIR}"
    COMMENT "Building static raylib ${RAYLIB_VER}"
    VERBATIM)
  add_custom_target(raylib_vendor DEPENDS "${RL_A}")

  add_library(raylib_local STATIC IMPORTED)
  set_target_properties(raylib_local PROPERTIES
    IMPORTED_LOCATION "${RL_A}"
    INTERFACE_INCLUDE_DIRECTORIES "${RL_SRC_DIR}")
  add_dependencies(raylib_local raylib_vendor)
endif()

set(APP_SOURCES
  src/main.c
  src/plat.c
  src/gfx.c
  src/ui.c
  src/map.c
  src/vis.c
  src/audio.c
  src/sdb.c
  src/rm.c
  src/config.c
  src/console.c
  src/net.c
  src/sentry.c)
set(FW_SOURCES
  src/fw/rm_data.c
  src/fw/rm_parse.c
  src/fw/rm_history.c)

add_executable(radioclock ${APP_SOURCES} ${FW_SOURCES})

if(NOT DEFINED GIT_REV OR NOT GIT_REV)
  execute_process(
    COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --short HEAD
    OUTPUT_VARIABLE GIT_REV
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
  if(NOT GIT_REV)
    set(GIT_REV unknown)
  endif()
endif()

target_compile_definitions(radioclock PRIVATE _GNU_SOURCE GIT_REV="${GIT_REV}")
target_compile_options(radioclock PRIVATE
  -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
  target_compile_options(radioclock PRIVATE -Wno-format-truncation)
endif()
target_include_directories(radioclock PRIVATE src src/fw)

# Link raylib, mpv, curl, freetype2, and OS-specific platform libraries.
if(USE_VENDORED_RAYLIB)
  target_link_libraries(radioclock PRIVATE raylib_local)
  if(APPLE)
    target_link_libraries(radioclock PRIVATE
      "-framework CoreVideo" "-framework IOKit" "-framework Cocoa" "-framework OpenGL")
  elseif(WIN32)
    target_link_libraries(radioclock PRIVATE opengl32 gdi32 winmm)
  else()
    target_link_libraries(radioclock PRIVATE GL X11 dl rt)
  endif()
elseif(WIN32)
  target_include_directories(radioclock PRIVATE "${RAYLIB_INCLUDE_DIR}")
  target_link_libraries(radioclock PRIVATE "${RAYLIB_LIBRARY}" opengl32 gdi32 winmm)
else()
  target_link_libraries(radioclock PRIVATE PkgConfig::RAYLIB)
endif()

if(WIN32)
  target_include_directories(radioclock PRIVATE "${MPV_INCLUDE_DIR}")
  target_link_libraries(radioclock PRIVATE "${MPV_LIBRARY}" Freetype::Freetype CURL::libcurl bcrypt m pthread)
elseif(APPLE)
  target_include_directories(radioclock PRIVATE "${MPV_INCLUDE_DIR}")
  target_link_libraries(radioclock PRIVATE "${MPV_LIBRARY}" PkgConfig::FREETYPE CURL::libcurl "-framework CoreText" "-framework CoreFoundation" m pthread)
else()
  target_link_libraries(radioclock PRIVATE PkgConfig::MPV PkgConfig::FREETYPE PkgConfig::CURL PkgConfig::FONTCONFIG m pthread)
endif()

# The binary looks for ./data next to itself (and then in the cwd). Copy it to
# the source root after an out-of-source build, the same way `make` does.
if(NOT CMAKE_CURRENT_BINARY_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  add_custom_command(TARGET radioclock POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:radioclock> "${CMAKE_CURRENT_SOURCE_DIR}/$<TARGET_FILE_NAME:radioclock>"
    COMMENT "Copy radioclock to the source root so ./data is found")
endif()

include(GNUInstallDirs)

install(TARGETS radioclock RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES desktop/radioclock.svg
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps)
install(FILES desktop/radioclock-48.png
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/48x48/apps
  RENAME radioclock.png)
install(FILES desktop/radioclock-128.png
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/128x128/apps
  RENAME radioclock.png)
install(FILES desktop/radioclock-256.png
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/256x256/apps
  RENAME radioclock.png)
install(FILES desktop/radioclock.desktop
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)

# Rewrite Exec= to the absolute bindir at install time so --prefix is honoured
# (the Makefile's sed on the installed .desktop file). install(FILES) first so
# the path is recorded in the install manifest for the uninstall target.
install(CODE "
  set(_desk_dir \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATAROOTDIR}/applications\")
  set(_icon_dir \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor\")
  set(_bindir \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
  file(READ \"\${_desk_dir}/radioclock.desktop\" _c)
  string(REGEX REPLACE \"Exec=[^\\n]*\" \"Exec=\${_bindir}/radioclock\" _c \"\${_c}\")
  file(WRITE \"\${_desk_dir}/radioclock.desktop\" \"\${_c}\")
  find_program(_uddb update-desktop-database)
  if(_uddb)
    execute_process(COMMAND \"\${_uddb}\" -q \"\${_desk_dir}\" ERROR_QUIET)
  endif()
  find_program(_guic gtk-update-icon-cache)
  if(_guic)
    execute_process(COMMAND \"\${_guic}\" -q -t -f \"\${_icon_dir}\" ERROR_QUIET)
  endif()
")

if(DATA)
  install(CODE "
    set(_data \"${DATA}\")
    if(NOT IS_DIRECTORY \"\${_data}/radiomap\")
      message(FATAL_ERROR \"DATA=\${_data} has no radiomap/ folder\")
    endif()
    get_filename_component(_data \"\${_data}\" REALPATH)
    if(DEFINED ENV{XDG_CONFIG_HOME} AND NOT \"\$ENV{XDG_CONFIG_HOME}\" STREQUAL \"\")
      set(_cfgdir \"\$ENV{XDG_CONFIG_HOME}/radioclock\")
    else()
      set(_cfgdir \"\$ENV{HOME}/.config/radioclock\")
    endif()
    file(MAKE_DIRECTORY \"\${_cfgdir}\")
    set(_ini \"\${_cfgdir}/config.ini\")
    if(EXISTS \"\${_ini}\")
      file(READ \"\${_ini}\" _c)
      string(REGEX REPLACE \"data_dir=[^\\n]*\\n?\" \"\" _c \"\${_c}\")
    else()
      set(_c \"\")
    endif()
    file(WRITE \"\${_ini}\" \"\${_c}data_dir=\${_data}\\n\")
    message(STATUS \"data_dir=\${_data} written to \${_ini}\")
  ")
endif()

# install_manifest-based uninstall (optional in the brief; `make uninstall` equivalent).
set(_uninst_in "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake.in")
file(WRITE "${_uninst_in}" [=[
if(NOT EXISTS "@CMAKE_CURRENT_BINARY_DIR@/install_manifest.txt")
  message(FATAL_ERROR "Cannot find install manifest: @CMAKE_CURRENT_BINARY_DIR@/install_manifest.txt")
endif()
file(READ "@CMAKE_CURRENT_BINARY_DIR@/install_manifest.txt" files)
string(REGEX REPLACE "\n" ";" files "${files}")
foreach(file ${files})
  set(p "$ENV{DESTDIR}${file}")
  if(IS_SYMLINK "${p}" OR EXISTS "${p}")
    message(STATUS "Removing ${p}")
    file(REMOVE "${p}")
  else()
    message(STATUS "Skipping missing ${p}")
  endif()
endforeach()
]=])
configure_file("${_uninst_in}" "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake" @ONLY)
add_custom_target(uninstall
  COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
  COMMENT "Uninstall based on install_manifest.txt")

message(STATUS "radioclock: build=${CMAKE_BUILD_TYPE} raylib=${USE_VENDORED_RAYLIB} (vendored 5.5 if TRUE) prefix=${CMAKE_INSTALL_PREFIX} rev=${GIT_REV}")
