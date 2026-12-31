# TEST(名前) を1件ずつ ctest に登録する。`ctest --preset debug -R <テスト名>` で1件だけ実行できる。
function(iv_add_tests target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "LABEL" "SOURCES;LIBRARIES")
    add_executable(${target} ${arg_SOURCES} support/test.h)
    target_include_directories(${target} PRIVATE support)
    target_link_libraries(${target} PRIVATE ${arg_LIBRARIES})
    iv_asan_runtime(${target})
    foreach(source IN LISTS arg_SOURCES)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
        file(STRINGS "${source}" lines REGEX "^TEST\\(")
        foreach(line IN LISTS lines)
            string(REGEX REPLACE "^TEST\\(([A-Za-z0-9_]+)\\).*" "\\1" name "${line}")
            add_test(NAME "${target}.${name}" COMMAND ${target} ${name})
            if(arg_LABEL)
                set_tests_properties("${target}.${name}" PROPERTIES LABELS "${arg_LABEL}" RUN_SERIAL TRUE)
            endif()
        endforeach()
    endforeach()
endfunction()

iv_add_tests(unit
    SOURCES unit/main.cpp unit/utf8_test.cpp unit/page_list_test.cpp unit/navigator_test.cpp
            unit/layout_test.cpp unit/app_update_test.cpp unit/auto_hide_test.cpp unit/viewer_state_test.cpp
            unit/preload_plan_test.cpp unit/memory_budget_test.cpp unit/zoom_test.cpp
            unit/library_test.cpp unit/reload_test.cpp unit/open_tally_test.cpp unit/saved_state_test.cpp unit/tile_layout_test.cpp
            unit/copy_test.cpp unit/settings_test.cpp unit/folder_filter_test.cpp unit/folder_records_test.cpp unit/amount_text_test.cpp unit/log_text_test.cpp unit/rating_csv_test.cpp unit/deletion_test.cpp
    LIBRARIES iv_core)

iv_add_tests(integration
    SOURCES integration/main.cpp integration/folder_test.cpp integration/decoder_test.cpp integration/loader_test.cpp integration/preloader_test.cpp integration/pdf_test.cpp
            integration/state_store_test.cpp integration/copy_store_test.cpp integration/copy_folder_test.cpp integration/file_deleter_test.cpp integration/log_test.cpp integration/date_time_test.cpp integration/group_runner_test.cpp integration/thumbnail_test.cpp integration/update_source_test.cpp integration/version_test.cpp
    LIBRARIES iv_platform advapi32 version)
target_compile_definitions(integration PRIVATE IV_APP_PATH=L"$<TARGET_FILE:ImageViewer>" IV_PROJECT_VERSION="${PROJECT_VERSION}")
add_dependencies(integration ImageViewer)

# 配布用のパッケージを、署名なしで作って中身を確かめる
add_test(NAME package.Contents COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass
    -File ${CMAKE_CURRENT_SOURCE_DIR}/package/package_test.ps1 -Binary $<TARGET_FILE:ImageViewer> -Version ${PROJECT_VERSION})
add_test(NAME package.Release COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass
    -File ${CMAKE_CURRENT_SOURCE_DIR}/package/release_test.ps1 -Binary $<TARGET_FILE:ImageViewer> -Symbols $<TARGET_PDB_FILE:ImageViewer> -Version ${PROJECT_VERSION})

# ログイン中のデスクトップが必要なので、通常のワークフローから外す。`ctest --preset ui-debug` で実行する。
iv_add_tests(ui LABEL ui
    SOURCES ui/main.cpp ui/app_test.cpp
    LIBRARIES iv_ui oleaut32)
target_compile_options(ui PRIVATE /bigobj) # テストが多く、asan の構成でオブジェクトファイルのセクションの上限を超える
target_sources(ui PRIVATE ${IV_UI_RESOURCES} support/app_driver.h)
target_include_directories(ui PRIVATE ${IV_UI_RESOURCE_DIRS})
target_compile_definitions(ui PRIVATE $<$<COMPILE_LANGUAGE:CXX>:IV_APP_PATH=L"$<TARGET_FILE:ImageViewer>">)
add_dependencies(ui ImageViewer)

# 計測用。合否は Release で判定する(scripts/perf.ps1、scripts/stress.ps1)。
add_executable(perf perf/perf.cpp ${IV_UI_RESOURCES})
target_include_directories(perf PRIVATE support ${IV_UI_RESOURCE_DIRS})
target_link_libraries(perf PRIVATE iv_ui)
iv_asan_runtime(perf)
