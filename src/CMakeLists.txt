add_library(iv_core STATIC
    core/auto_hide.cpp core/auto_hide.h
    core/image_format.cpp core/image_format.h
    core/layout.cpp core/layout.h
    core/load_error.h
    core/navigator.cpp core/navigator.h
    core/page_list.cpp core/page_list.h
    core/utf8.cpp core/utf8.h
    core/viewer_state.cpp core/viewer_state.h)
target_include_directories(iv_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
