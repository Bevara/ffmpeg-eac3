cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(FF_SRC_EAC3
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_eac3.c
        ${CMAKE_CURRENT_SOURCE_DIR}/eac3_stubs.c
)

SET(FF_LIB_EAC3
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libavcodec.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libavutil.a
)

SET(FF_INCLUDE_EAC3
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# these define functions of the C library: the compiler must not turn them into calls to themselves
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/eac3_stubs.c PROPERTIES COMPILE_FLAGS "-fno-builtin")

add_filter(ffmpeg-eac3
        "${FF_SRC_EAC3}"
        "${FF_LIB_EAC3}"
        []
        GPAC_HAS_FFMPEG
        "${FF_INCLUDE_EAC3}"
        ""
        "1")
