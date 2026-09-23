cmake_minimum_required(VERSION 3.16)

project(eko VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# 统一构建入口：eko 编译器可执行文件由 interpreter/ 下所有 .cpp 编译而成。
# Interpreter.hpp 为 header-only；interpreter.cpp 仅含 STUB 实现，不参与构建。
# src/main.cpp 为旧入口，已废弃，由 interpreter/main.cpp 取代。
file(GLOB_RECURSE SOURCES "interpreter/*.cpp" "interpreter/**/*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "interpreter/interpreter\\.cpp$")
list(FILTER SOURCES EXCLUDE REGEX "interpreter/test_struct\\.cpp$")
file(GLOB_RECURSE HEADERS "include/*.h" "interpreter/**/*.hpp")

add_executable(${PROJECT_NAME} ${SOURCES})

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/interpreter
)

# 版本宏：供 main.cpp 的 --version 使用
target_compile_definitions(${PROJECT_NAME} PRIVATE
    EKO_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    EKO_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    EKO_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)

set_target_properties(${PROJECT_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# 10.1 测试运行器
add_executable(eko_test_runner test/test_runner.cpp)
target_include_directories(eko_test_runner PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/interpreter
)
set_target_properties(eko_test_runner PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# C++ 单元测试
add_executable(eko_unit_test test/unit_test_main.cpp)
target_include_directories(eko_unit_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/interpreter
)
set_target_properties(eko_unit_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
