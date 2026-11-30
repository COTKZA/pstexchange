cmake_minimum_required(VERSION 3.16)
project(pststream LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

include(CheckCSourceCompiles)

# ---------------------------------------------------------------------------
# Dependencies: zlib, iconv, threads
# ---------------------------------------------------------------------------
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

set(PST_EXTRA_LIBS "")
if(MINGW)
    find_library(ICONV_LIBRARY NAMES iconv libiconv REQUIRED)
    list(APPEND PST_EXTRA_LIBS ${ICONV_LIBRARY} shell32)
endif()

# Detect whether iconv() second arg is `const char **` or `char **`
set(CMAKE_REQUIRED_LIBRARIES ${PST_EXTRA_LIBS})
check_c_source_compiles("
#include <iconv.h>
int main(void) {
    iconv_t cd = 0;
    const char *in = 0;
    size_t il = 0, ol = 0;
    char *out = 0;
    (void)iconv(cd, &in, &il, &out, &ol);
    return 0;
}
" ICONV_SECOND_ARG_IS_CONST)

if(ICONV_SECOND_ARG_IS_CONST)
    set(PST_ICONV_CONST "const")
else()
    set(PST_ICONV_CONST "")
endif()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/src/config.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/config.h
    @ONLY
)

# ---------------------------------------------------------------------------
# Third-party: libdeflate (static, SIMD runtime dispatch enabled)
# ---------------------------------------------------------------------------
set(LIBDEFLATE_BUILD_STATIC_LIB ON CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_GZIP OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LIBDEFLATE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/libdeflate)

# ---------------------------------------------------------------------------
# Third-party: libpst core (6 C files, zero autotools/libgsf/regex needed)
# ---------------------------------------------------------------------------
set(LIBPST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libpst/src)
add_library(pstcore STATIC
    ${LIBPST_DIR}/debug.c
    ${LIBPST_DIR}/libpst.c
    ${LIBPST_DIR}/libstrfunc.c
    ${LIBPST_DIR}/lzfu.c
    ${LIBPST_DIR}/timeconv.c
    ${LIBPST_DIR}/vbuf.c
)
target_include_directories(pstcore PUBLIC
    ${LIBPST_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_compile_definitions(pstcore PRIVATE
    HAVE_CONFIG_H=1
    _FILE_OFFSET_BITS=64
)
target_compile_options(pstcore PRIVATE -O3 -w)
target_link_libraries(pstcore PUBLIC ZLIB::ZLIB ${PST_EXTRA_LIBS})

if(MINGW)
    # Force-include UTF-8 fopen shim for libpst.c so Thai/Unicode Windows paths work natively!
    set_source_files_properties(${LIBPST_DIR}/libpst.c PROPERTIES
        COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/libpst_win_shim.h"
    )
    target_include_directories(pstcore PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endif()

# ---------------------------------------------------------------------------
# Main executable: pststream
# ---------------------------------------------------------------------------
add_executable(pststream
    src/membuf.c
    src/eml_writer.c
    src/zip64_writer.cpp
    src/proc_win_posix.cpp
    src/worker.cpp
    src/coordinator.cpp
    src/main.cpp
)
target_include_directories(pststream PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${LIBPST_DIR}
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_compile_definitions(pststream PRIVATE
    HAVE_CONFIG_H=1
    _FILE_OFFSET_BITS=64
)
target_compile_options(pststream PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(pststream PRIVATE
    pstcore
    libdeflate_static
    ZLIB::ZLIB
    Threads::Threads
    ${PST_EXTRA_LIBS}
)

if(MINGW)
    target_link_options(pststream PRIVATE -static -static-libgcc -static-libstdc++)
endif()
