cmake_minimum_required(VERSION 3.20)
project(chiaki_videotoolbox_mapping_bench LANGUAGES C CXX)

find_package(PkgConfig REQUIRED)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec)
pkg_check_modules(PLACEBO REQUIRED IMPORTED_TARGET libplacebo)

add_executable(videotoolbox-mapping-bench main.cpp)
target_compile_features(videotoolbox-mapping-bench PRIVATE cxx_std_17)
target_include_directories(videotoolbox-mapping-bench PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../gui/include")
target_compile_definitions(videotoolbox-mapping-bench PRIVATE PL_LIBAV_IMPLEMENTATION=0)

# libplacebo's FFmpeg convenience API is emitted from this C translation unit,
# matching gui/src/libav_impl.c in the production build.
add_library(placebo-libav-impl STATIC "${CMAKE_CURRENT_LIST_DIR}/../../../gui/src/libav_impl.c")
target_link_libraries(placebo-libav-impl PUBLIC PkgConfig::AVUTIL PkgConfig::AVCODEC PkgConfig::PLACEBO)
target_link_libraries(videotoolbox-mapping-bench PRIVATE PkgConfig::AVUTIL PkgConfig::AVCODEC PkgConfig::PLACEBO placebo-libav-impl)

enable_testing()
add_test(NAME videotoolbox-mapping-bench COMMAND videotoolbox-mapping-bench)
set_tests_properties(videotoolbox-mapping-bench PROPERTIES
  SKIP_RETURN_CODE 77
  ENVIRONMENT "VK_DRIVER_FILES=/Applications/chiaki-ng.app/Contents/Resources/vulkan/icd.d/MoltenVK_icd.json")
