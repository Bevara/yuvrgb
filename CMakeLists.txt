cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic -fvisibility=hidden)

SET(YUVRGB_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/cvt_yuvrgb.c
        ${CMAKE_CURRENT_SOURCE_DIR}/yuvrgb.c
)

SET(YUVRGB_INC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_filter(yuvrgb
        "${YUVRGB_SRC}"
        ""
        []
        ""
        "${YUVRGB_INC}"
        ""
        "1")
