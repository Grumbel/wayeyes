cmake_minimum_required(VERSION 3.13)
project(wayeyes C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)

# ---------------------------------------------------------------------------
# Generate xdg-shell client protocol bindings with wayland-scanner.
# ---------------------------------------------------------------------------

pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
if(NOT WAYLAND_PROTOCOLS_DIR)
    message(FATAL_ERROR "Could not determine wayland-protocols data directory")
endif()

find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner)
if(NOT WAYLAND_SCANNER_EXECUTABLE)
    pkg_get_variable(WAYLAND_SCANNER_EXECUTABLE wayland-scanner wayland_scanner)
endif()
if(NOT WAYLAND_SCANNER_EXECUTABLE)
    message(FATAL_ERROR "wayland-scanner not found (needed to generate xdg-shell bindings)")
endif()

set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
if(NOT EXISTS "${XDG_SHELL_XML}")
    message(FATAL_ERROR "xdg-shell.xml not found at ${XDG_SHELL_XML}")
endif()

set(GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GENERATED_DIR}")

set(XDG_SHELL_CLIENT_HEADER "${GENERATED_DIR}/xdg-shell-client-protocol.h")
set(XDG_SHELL_PRIVATE_CODE "${GENERATED_DIR}/xdg-shell-protocol.c")

add_custom_command(
    OUTPUT "${XDG_SHELL_CLIENT_HEADER}"
    COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header
            "${XDG_SHELL_XML}" "${XDG_SHELL_CLIENT_HEADER}"
    DEPENDS "${XDG_SHELL_XML}"
    COMMENT "Generating xdg-shell client header"
    VERBATIM
)

add_custom_command(
    OUTPUT "${XDG_SHELL_PRIVATE_CODE}"
    COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code
            "${XDG_SHELL_XML}" "${XDG_SHELL_PRIVATE_CODE}"
    DEPENDS "${XDG_SHELL_XML}"
    COMMENT "Generating xdg-shell protocol marshalling code"
    VERBATIM
)

# ---------------------------------------------------------------------------
# wayeyes executable
# ---------------------------------------------------------------------------

add_executable(wayeyes
    src/main.c
    "${XDG_SHELL_PRIVATE_CODE}"
    "${XDG_SHELL_CLIENT_HEADER}"
)

target_include_directories(wayeyes PRIVATE "${GENERATED_DIR}")

target_link_libraries(wayeyes PRIVATE
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::CAIRO
    m
)

install(TARGETS wayeyes RUNTIME DESTINATION bin)
