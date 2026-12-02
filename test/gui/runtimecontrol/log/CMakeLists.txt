cmake_minimum_required(VERSION 3.16)
project(runtimelog_tests LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Core Test)
enable_testing()
add_executable(runtimelog_tests runtimelog_test.cpp
    ../../../../gui/src/runtimelog.cpp ../../../../gui/src/sessionlog.cpp
    ../../../../lib/src/log.c)
target_include_directories(runtimelog_tests PRIVATE ../../../../gui/include ../../../../lib/include)
target_compile_definitions(runtimelog_tests PRIVATE CHIAKI_VERSION="test")
target_link_libraries(runtimelog_tests PRIVATE Qt6::Core Qt6::Test)
add_test(NAME runtimelog COMMAND runtimelog_tests)
