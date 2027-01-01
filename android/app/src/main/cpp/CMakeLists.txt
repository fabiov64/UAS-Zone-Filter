cmake_minimum_required(VERSION 3.22.1)
project("uaszonefilter")

add_library(
    uaszonefilter
    SHARED
    ../../../../../core.c
    ../../../../../json.c
    native_bridge.c
)

target_include_directories(uaszonefilter PRIVATE ../../../../../)

find_library(log-lib log)

target_link_libraries(
    uaszonefilter
    ${log-lib}
)

target_compile_options(uaszonefilter PRIVATE -Wall -Wextra -O2)
