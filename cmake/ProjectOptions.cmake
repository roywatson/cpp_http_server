# Compiler warnings, sanitizers and clang-tidy for the project's own targets.
#
# These are applied per target with http_configure_target(), never globally, so
# third-party code pulled in with FetchContent (e.g. Catch2) is left alone.

include_guard(GLOBAL)

add_library(http_project_options INTERFACE)

# ---- Warnings ---------------------------------------------------------------

set(_http_common_warnings
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
    -Wnon-virtual-dtor
    -Wold-style-cast
    -Wcast-align
    -Woverloaded-virtual
    -Wnull-dereference
    -Wdouble-promotion
    -Wimplicit-fallthrough
    -Wformat=2)

set(_http_gcc_warnings
    -Wuseless-cast
    -Wduplicated-cond
    -Wduplicated-branches
    -Wlogical-op
    -Wmisleading-indentation)

target_compile_options(http_project_options INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:${_http_common_warnings}>
    $<$<CXX_COMPILER_ID:GNU>:${_http_gcc_warnings}>
    $<$<AND:$<BOOL:${HTTP_WARNINGS_AS_ERRORS}>,$<CXX_COMPILER_ID:GNU,Clang,AppleClang>>:-Werror>)

# ---- Standard library hardening ---------------------------------------------

# Debug builds turn on the standard library's precondition checks (bounds
# checks on operator[], front() on an empty container, etc.), so a violation
# traps instead of becoming undefined behaviour.
#
# Fuzzing builds turn them on too, so the fuzzers catch such bugs as well.
set(_http_hardened $<OR:$<CONFIG:Debug>,$<BOOL:${HTTP_BUILD_FUZZERS}>>)
target_compile_definitions(http_project_options INTERFACE
    $<${_http_hardened}:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG>
    $<${_http_hardened}:_GLIBCXX_ASSERTIONS>)

# ---- Sanitizers -------------------------------------------------------------

if(HTTP_SANITIZER STREQUAL "address")
    set(_http_sanitizer_flags -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
elseif(HTTP_SANITIZER STREQUAL "thread")
    set(_http_sanitizer_flags -fsanitize=thread -fno-omit-frame-pointer)
elseif(NOT HTTP_SANITIZER STREQUAL "")
    message(FATAL_ERROR "Unknown HTTP_SANITIZER '${HTTP_SANITIZER}' (expected '', 'address' or 'thread')")
endif()

if(DEFINED _http_sanitizer_flags)
    message(STATUS "Sanitizer: ${HTTP_SANITIZER}")
    target_compile_options(http_project_options INTERFACE ${_http_sanitizer_flags})
    target_link_options(http_project_options INTERFACE ${_http_sanitizer_flags})
endif()

# ---- Fuzzing ----------------------------------------------------------------

# Coverage instrumentation for all project code, so libFuzzer can see which
# paths through the library an input reached. Only the fuzz targets link the
# fuzzer runtime itself (-fsanitize=fuzzer, in fuzz/CMakeLists.txt).
if(HTTP_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "HTTP_BUILD_FUZZERS needs LLVM Clang (found ${CMAKE_CXX_COMPILER_ID} "
                            "${CMAKE_CXX_COMPILER}); install LLVM or set CXX to its clang++")
    endif()
    message(STATUS "Fuzzers: ${CMAKE_CXX_COMPILER}")
    target_compile_options(http_project_options INTERFACE -fsanitize=fuzzer-no-link)
endif()

# ---- clang-tidy -------------------------------------------------------------

if(HTTP_ENABLE_CLANG_TIDY)
    # Homebrew's LLVM is keg-only, so look there as well as on PATH.
    find_program(HTTP_CLANG_TIDY_EXE
        NAMES clang-tidy
        HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)
    if(NOT HTTP_CLANG_TIDY_EXE)
        message(FATAL_ERROR "HTTP_ENABLE_CLANG_TIDY is ON but clang-tidy was not found")
    endif()
    message(STATUS "clang-tidy: ${HTTP_CLANG_TIDY_EXE}")
endif()

# Apply the project's build settings to one of its own targets.
function(http_configure_target target)
    target_link_libraries(${target} PRIVATE http_project_options)
    if(HTTP_ENABLE_CLANG_TIDY)
        set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${HTTP_CLANG_TIDY_EXE}")
    endif()
endfunction()
