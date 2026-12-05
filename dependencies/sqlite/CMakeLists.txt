# 指定 CMake 最低版本要求（根据你的环境调整，3.10 是比较通用的版本）
cmake_minimum_required(VERSION 3.10)

# 设置项目名称和使用的编程语言（C/CXX 可选）
project(sqlite C)

# 设置 C 语言标准（可选，根据需求指定，比如 C99/C11）
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# 1. 收集源文件（指定要编译的 .c 文件）
# GLOB 会自动匹配 src 目录下所有 .c 文件，简单场景下使用很方便
file(GLOB LIB_SOURCES "./*.c")

# 2. 生成静态库
# add_library(库名称 STATIC 源文件列表)
# STATIC 表示生成静态库（Windows 下是 .lib，Linux/Mac 下是 .a）
add_library(${PROJECT_NAME} STATIC ${LIB_SOURCES})

# 3. 指定头文件目录（让使用这个库的项目能找到头文件）
# PUBLIC 表示头文件对库本身和链接该库的目标都可见
target_include_directories(${PROJECT_NAME}
    #PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
)