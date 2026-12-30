# 試作用。製品のコードには流用しない(docs/prototype-plan.md)

function(iv_asan_runtime target)
    if(IV_ASAN)
        get_filename_component(_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_bin}/clang_rt.asan_dynamic-x86_64.dll" "$<TARGET_FILE_DIR:${target}>")
    endif()
endfunction()

add_library(proto_core STATIC core/plan.cpp core/plan.h core/stats.h)
target_include_directories(proto_core PUBLIC core)

add_library(proto_win STATIC win/decode.cpp win/decode.h win/pdf.cpp win/loader.cpp win/loader.h)
target_include_directories(proto_win PUBLIC win)
target_link_libraries(proto_win PUBLIC proto_core windowscodecs ole32 shlwapi WindowsApp)

add_executable(proto_tests tests/tests.cpp)
target_link_libraries(proto_tests PRIVATE proto_win)
iv_asan_runtime(proto_tests)
add_test(NAME proto_tests COMMAND proto_tests)

add_executable(proto_gen win/gen.cpp)
target_link_libraries(proto_gen PRIVATE proto_win)
iv_asan_runtime(proto_gen)

add_executable(proto_bench win/bench.cpp)
target_link_libraries(proto_bench PRIVATE proto_win)
iv_asan_runtime(proto_bench)

add_executable(proto_viewer win/viewer.cpp win/app.manifest)
target_link_libraries(proto_viewer PRIVATE proto_win d3d11 dxgi d2d1 dwrite user32 gdi32)
iv_asan_runtime(proto_viewer)

add_executable(proto_tiles win/tiles.cpp win/app.manifest)
target_link_libraries(proto_tiles PRIVATE proto_win comctl32 oleaut32 user32 gdi32)
iv_asan_runtime(proto_tiles)
