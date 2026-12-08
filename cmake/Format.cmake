# `format` and `format-check` targets driven by clang-format.
#
#   cmake --build --preset debug --target format        # rewrite sources in place
#   cmake --build --preset debug --target format-check  # fail if anything is unformatted

include_guard(GLOBAL)

find_program(HTTP_CLANG_FORMAT_EXE
    NAMES clang-format
    HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)

if(NOT HTTP_CLANG_FORMAT_EXE)
    message(STATUS "clang-format not found: format targets disabled")
    return()
endif()

file(GLOB_RECURSE _http_format_sources CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/include/*.hpp"
    "${PROJECT_SOURCE_DIR}/src/*.hpp"
    "${PROJECT_SOURCE_DIR}/src/*.cpp"
    "${PROJECT_SOURCE_DIR}/app/*.cpp"
    "${PROJECT_SOURCE_DIR}/tests/*.hpp"
    "${PROJECT_SOURCE_DIR}/tests/*.cpp")

add_custom_target(format
    COMMAND "${HTTP_CLANG_FORMAT_EXE}" -i ${_http_format_sources}
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Formatting sources with clang-format"
    VERBATIM)

add_custom_target(format-check
    COMMAND "${HTTP_CLANG_FORMAT_EXE}" --dry-run --Werror ${_http_format_sources}
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Checking source formatting with clang-format"
    VERBATIM)
