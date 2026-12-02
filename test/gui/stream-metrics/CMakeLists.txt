cmake_minimum_required(VERSION 3.16)
project(stream_frame_metrics LANGUAGES CXX)

find_package(PkgConfig REQUIRED)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)

add_executable(stream-frame-metrics main.cpp)
target_compile_features(stream-frame-metrics PRIVATE cxx_std_17)
target_include_directories(stream-frame-metrics PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../gui/include")

target_link_libraries(stream-frame-metrics PRIVATE PkgConfig::AVUTIL)

add_executable(stream-content-benchmark benchmark.cpp)
target_compile_features(stream-content-benchmark PRIVATE cxx_std_17)
target_include_directories(stream-content-benchmark PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../gui/include")
target_link_libraries(stream-content-benchmark PRIVATE PkgConfig::AVUTIL)

add_executable(stream-content-classifier classifier.cpp)
target_compile_features(stream-content-classifier PRIVATE cxx_std_17)
target_include_directories(stream-content-classifier PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../gui/include")
target_link_libraries(stream-content-classifier PRIVATE PkgConfig::AVUTIL)
target_compile_definitions(stream-content-classifier PRIVATE CONTENT_FIXTURE="${CMAKE_CURRENT_LIST_DIR}/content-probe-fixture.tsv")

enable_testing()
add_test(NAME stream-frame-metrics COMMAND stream-frame-metrics)
add_test(NAME stream-content-classifier COMMAND stream-content-classifier)
