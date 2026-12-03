cmake_minimum_required(VERSION 3.20)
project(FaceRestore CXX RC)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ORT ${CMAKE_SOURCE_DIR}/deps/Microsoft.ML.OnnxRuntime.DirectML)
set(DML ${CMAKE_SOURCE_DIR}/deps/Microsoft.AI.DirectML)

add_executable(FaceRestore WIN32 src/main.cpp src/pipeline.cpp src/image.cpp src/app.rc src/app.manifest)
target_include_directories(FaceRestore PRIVATE ${ORT}/build/native/include)
target_compile_definitions(FaceRestore PRIVATE UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
target_compile_options(FaceRestore PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(FaceRestore PRIVATE ${ORT}/runtimes/win-x64/native/onnxruntime.lib
  dxgi windowscodecs ole32 oleaut32 comctl32 comdlg32 shell32 user32 gdi32)

add_custom_command(TARGET FaceRestore POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${ORT}/runtimes/win-x64/native/onnxruntime.dll
    ${DML}/bin/x64-win/DirectML.dll
    $<TARGET_FILE_DIR:FaceRestore>)
