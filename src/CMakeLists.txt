add_library(iv_core STATIC
    core/amount_text.cpp core/amount_text.h
    core/app_update.cpp core/app_update.h
    core/auto_hide.cpp core/auto_hide.h
    core/copy_index.cpp core/copy_index.h
    core/copy_plan.cpp core/copy_plan.h
    core/deletion.cpp core/deletion.h
    core/folder_diff.cpp core/folder_diff.h
    core/folder_filter.h
    core/folder_order.h
    core/folder_records.cpp core/folder_records.h
    core/image_format.cpp core/image_format.h
    core/layout.cpp core/layout.h
    core/library.cpp core/library.h
    core/load_error.h
    core/log_text.cpp core/log_text.h
    core/memory_budget.cpp core/memory_budget.h
    core/navigator.cpp core/navigator.h
    core/notice.cpp core/notice.h
    core/open_tally.cpp core/open_tally.h
    core/page_list.cpp core/page_list.h
    core/preload_plan.cpp core/preload_plan.h
    core/rating.h
    core/rating_csv.cpp core/rating_csv.h
    core/reload_queue.cpp core/reload_queue.h
    core/saved_state.cpp core/saved_state.h
    core/settings.cpp core/settings.h
    core/text_lines.h
    core/tile_layout.cpp core/tile_layout.h
    core/utf8.cpp core/utf8.h
    core/viewer_state.cpp core/viewer_state.h
    core/zoom.cpp core/zoom.h)
target_include_directories(iv_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(iv_platform STATIC
    platform/copy_folder.cpp platform/copy_folder.h
    platform/copy_store.cpp platform/copy_store.h
    platform/date_time.cpp platform/date_time.h
    platform/file_deleter.cpp platform/file_deleter.h
    platform/folder_reader.cpp platform/folder_reader.h
    platform/group_runner.cpp platform/group_runner.h
    platform/handles.h
    platform/image_decoder.cpp platform/image_decoder.h
    platform/image_shrinker.cpp platform/image_shrinker.h
    platform/monitors.cpp platform/monitors.h
    platform/latest_runner.cpp platform/latest_runner.h
    platform/location.cpp platform/location.h
    platform/log.cpp platform/log.h
    platform/natural_order.cpp platform/natural_order.h
    platform/page_loader.cpp platform/page_loader.h
    platform/pdf_document.cpp platform/pdf_document.h
    platform/preloader.cpp platform/preloader.h
    platform/sign_in.cpp platform/sign_in.h
    platform/state_store.cpp platform/state_store.h
    platform/text_file.cpp platform/text_file.h
    platform/thumbnail.cpp platform/thumbnail.h
    platform/update_source.cpp platform/update_source.h
    platform/win_error.cpp platform/win_error.h)
target_link_libraries(iv_platform PUBLIC iv_core mpr windowscodecs ole32 shell32 shlwapi shcore windowsapp xmllite)

configure_file(ui/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/version.h)
add_library(iv_ui STATIC
    ui/bottom_bar.cpp ui/bottom_bar.h
    ui/edge_button.cpp ui/edge_button.h ui/icon_font.h
    ui/folder_picker.cpp ui/folder_picker.h
    ui/taskbar.cpp ui/taskbar.h
    ui/folder_tiles.cpp ui/folder_tiles.h
    ui/confirm.h
    ui/history_dialog.cpp ui/history_dialog.h
    ui/image_view.cpp ui/image_view.h
    ui/main_window.cpp ui/main_window.h
    ui/notice_bar.cpp ui/notice_bar.h
    ui/filter_dialog.cpp ui/filter_dialog.h
    ui/ratings_dialog.cpp ui/ratings_dialog.h
    ui/resource.h
    ui/settings_dialog.cpp ui/settings_dialog.h
    ui/theme.h
    ui/window.h)
target_include_directories(iv_ui PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/generated) # version.h
target_link_libraries(iv_ui PUBLIC iv_platform comctl32 d2d1 d3d11 dwrite dxgi gdi32 shell32 user32)

# 文字列とマニフェストは、実行ファイルごとに組み込む。
set(IV_UI_RESOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/ui/app.rc ${CMAKE_CURRENT_SOURCE_DIR}/ui/app.manifest CACHE INTERNAL "")
set(IV_UI_RESOURCE_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/ui ${CMAKE_CURRENT_BINARY_DIR}/generated CACHE INTERNAL "")

add_executable(ImageViewer WIN32 ui/main.cpp ${IV_UI_RESOURCES})
target_include_directories(ImageViewer PRIVATE ${IV_UI_RESOURCE_DIRS})
target_link_libraries(ImageViewer PRIVATE iv_ui)
iv_asan_runtime(ImageViewer)
