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

add_library(iv_platform STATIC
    platform/folder_reader.cpp platform/folder_reader.h
    platform/handles.h
    platform/image_decoder.cpp platform/image_decoder.h
    platform/latest_runner.cpp platform/latest_runner.h
    platform/natural_order.cpp platform/natural_order.h
    platform/page_loader.cpp platform/page_loader.h
    platform/win_error.cpp platform/win_error.h)
target_link_libraries(iv_platform PUBLIC iv_core windowscodecs ole32 shlwapi)
