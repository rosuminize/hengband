cmake_minimum_required(VERSION 3.22.1)
project(hengband_android LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(HENGBAND_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(HENGBAND_SRC_DIR "${HENGBAND_ROOT}/src")

file(GLOB_RECURSE HENGBAND_SOURCES CONFIGURE_DEPENDS
    "${HENGBAND_SRC_DIR}/*.cpp"
)
list(APPEND HENGBAND_SOURCES "${HENGBAND_SRC_DIR}/external-lib/fmt/format.cc")

# デスクトップ専用・Windows専用・テスト用ソースを除外
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-win\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-x11\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-gcu\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-cap\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/stdafx\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-win/")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/test/")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-unix/x11-")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-unix/unix-music\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-unix/unix-sound\\.cpp$")
list(FILTER HENGBAND_SOURCES EXCLUDE REGEX "/src/main-unix/unix-spawn-player\\.cpp$")

add_library(hengband_android SHARED ${HENGBAND_SOURCES})

target_include_directories(hengband_android PRIVATE
    "${HENGBAND_SRC_DIR}"
)

target_include_directories(hengband_android SYSTEM PRIVATE
    "${HENGBAND_SRC_DIR}/external-lib/include"
)

target_compile_definitions(hengband_android PRIVATE
    JP=1
    DISABLE_NET=1
    HAVE_USLEEP=1
    HAVE_STDINT_H=1
    HAVE_UNISTD_H=1
    HAVE_FCNTL_H=1
    HAVE_SYS_FILE_H=1
    HAVE_SYS_TIME_H=1
    HAVE_MKDIR=1
    HAVE_MKSTEMP=1
    HAVE_SELECT=1
    HAVE_SOCKET=1
    HAVE_STRTOL=1
    HAVE_GETHOSTNAME=1
    DEFAULT_LIB_PATH="./lib/"
    DEFAULT_VAR_PATH="./lib/"
)

target_compile_options(hengband_android PRIVATE
    -UANDROID
    -fsigned-char
    -O2
    -fexceptions
    -frtti
    -Wno-unused-parameter
    -Wno-deprecated-declarations
)

target_precompile_headers(hengband_android PRIVATE
    "${HENGBAND_SRC_DIR}/stdafx.h"
)

find_library(log-lib log)
target_link_libraries(hengband_android PRIVATE
    ${log-lib}
)
