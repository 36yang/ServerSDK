cmake_minimum_required(VERSION 4.0)

# ServerSDK 依赖库统一构建入口。
#
# 用法（在仓库根目录执行）：
#   cmake -S build -B build/build_win_x64 -G "Visual Studio 16 2019" -A x64
#
# 生成后的工程位于 build/build_win_x64 下（*.sln / *.vcxproj），
# 包含 dependencies 下 kcp、libjuice、libuv、mbedtls、sqlite 的全部库目标。
#
# 可选开关：
#   -DDEPS_BUILD_SHARED=ON   构建动态库（默认 OFF，构建静态库）
#   -DDEPS_BUILD_TESTS=ON    同时构建各依赖自带的测试/示例程序（默认 OFF）

project(ServerSDK_Dependencies LANGUAGES C CXX)

# 启用解决方案目录（VS 中的文件夹分组）
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

set(DEPS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../dependencies")
if(NOT EXISTS "${DEPS_ROOT}")
    message(FATAL_ERROR "dependencies directory not found: ${DEPS_ROOT}")
endif()

# 安装到 ServerSDK/install/<Config>：
#   ServerSDK/install/Debug/{include,lib,bin}
#   ServerSDK/install/Release/{include,lib,bin}
# 这样不同编译配置不会相互覆盖，也不会落到 C:/Program Files 等系统目录。
get_filename_component(DEPS_INSTALL_ROOT "${CMAKE_CURRENT_LIST_DIR}/../install" ABSOLUTE)
set(CMAKE_INSTALL_PREFIX "${DEPS_INSTALL_ROOT}" CACHE PATH "Install prefix" FORCE)
set(CMAKE_INSTALL_INCLUDEDIR "include" CACHE PATH "Install include dir" FORCE)
set(CMAKE_INSTALL_LIBDIR "lib" CACHE PATH "Install lib dir" FORCE)
set(CMAKE_INSTALL_BINDIR "bin" CACHE PATH "Install bin dir" FORCE)

# 安装时把前缀追加为 install/<Config>，路径基于安装脚本位置动态计算，
# 整个目录移动后无需改脚本即可装到新位置。
file(RELATIVE_PATH DEPS_INSTALL_ROOT_REL "${CMAKE_BINARY_DIR}" "${DEPS_INSTALL_ROOT}")
install(CODE "
    get_filename_component(_deps_install_root \"\${CMAKE_CURRENT_LIST_DIR}/${DEPS_INSTALL_ROOT_REL}\" ABSOLUTE)
    set(CMAKE_INSTALL_PREFIX \"\${_deps_install_root}/\${CMAKE_INSTALL_CONFIG_NAME}\")
    message(STATUS \"Dependencies install prefix: \${CMAKE_INSTALL_PREFIX}\")
")

option(DEPS_BUILD_SHARED "Build dependency libraries as shared libraries" OFF)
option(DEPS_BUILD_TESTS "Build dependency tests and example programs" OFF)

set(BUILD_SHARED_LIBS ${DEPS_BUILD_SHARED} CACHE BOOL "Build shared libraries" FORCE)

# libuv 与 mbedtls 不跟随 BUILD_SHARED_LIBS，需要单独同步。
set(LIBUV_BUILD_SHARED ${DEPS_BUILD_SHARED} CACHE BOOL "Build libuv shared lib" FORCE)

# 关闭 libuv 的 clang-tidy 支持，避免生成大量 tidy-* 自定义目标。
set(ENABLE_CLANG_TIDY OFF CACHE BOOL "Enable clang-tidy checks" FORCE)
if(DEPS_BUILD_SHARED)
    set(USE_STATIC_MBEDTLS_LIBRARY OFF CACHE BOOL "Build Mbed TLS static library" FORCE)
    set(USE_SHARED_MBEDTLS_LIBRARY ON CACHE BOOL "Build Mbed TLS shared library" FORCE)
else()
    set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "Build Mbed TLS static library" FORCE)
    set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "Build Mbed TLS shared library" FORCE)
endif()

# 各依赖库的测试/示例开关，必须在 add_subdirectory 之前写入缓存。
# kcp/libuv 使用 BUILD_TESTING，libjuice 使用 NO_TESTS，mbedtls 使用 ENABLE_TESTING/ENABLE_PROGRAMS。
if(DEPS_BUILD_TESTS)
    set(_deps_enable_tests ON)
    set(_deps_disable_tests OFF)
else()
    set(_deps_enable_tests OFF)
    set(_deps_disable_tests ON)
endif()

set(BUILD_TESTING ${_deps_enable_tests} CACHE BOOL "Build testing tree" FORCE)
set(NO_TESTS ${_deps_disable_tests} CACHE BOOL "Disable libjuice tests" FORCE)
set(LIBUV_BUILD_TESTS ${_deps_enable_tests} CACHE BOOL "Build libuv tests" FORCE)
set(ENABLE_TESTING ${_deps_enable_tests} CACHE BOOL "Build Mbed TLS tests" FORCE)
set(ENABLE_PROGRAMS ${_deps_enable_tests} CACHE BOOL "Build Mbed TLS programs" FORCE)

# mbedtls 默认把告警当错误，MSVC 下容易因第三方告警构建失败，这里关闭。
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "Treat compiler warnings as errors" FORCE)
# 作为子工程构建，不需要安装导出配置。
set(MBEDTLS_AS_SUBPROJECT ON CACHE BOOL "Build Mbed TLS as a subproject" FORCE)
# 不生成 mbedtls 的 apidoc 目标。
set(MBEDTLS_BUILD_APIDOC OFF CACHE BOOL "Build the apidoc target" FORCE)

# 按依赖关系由底层到上层添加。
add_subdirectory("${DEPS_ROOT}/mbedtls" mbedtls)
add_subdirectory("${DEPS_ROOT}/libuv" libuv)

# libjuice 只保留静态库：其 CMake 会按 BUILD_SHARED_LIBS 决定 juice 的类型，
# 这里在该子目录作用域内强制为静态，构建完成后恢复原值。
set(_deps_shared_libs_backup "${BUILD_SHARED_LIBS}")
set(BUILD_SHARED_LIBS OFF)
add_subdirectory("${DEPS_ROOT}/libjuice" libjuice)
set(BUILD_SHARED_LIBS "${_deps_shared_libs_backup}")
unset(_deps_shared_libs_backup)

add_subdirectory("${DEPS_ROOT}/kcp" kcp)
add_subdirectory("${DEPS_ROOT}/sqlite" sqlite)

if(TARGET sqlite)
    set_target_properties(sqlite PROPERTIES FOLDER "sqlite")
    install(TARGETS sqlite
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES
        "${DEPS_ROOT}/sqlite/sqlite3.h"
        "${DEPS_ROOT}/sqlite/sqlite3ext.h"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
endif()

# 将各依赖的目标归入对应的解决方案目录。
foreach(_target mbedcrypto mbedx509 mbedtls lib)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES FOLDER "mbed")
    endif()
endforeach()
foreach(_target everest p256m)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES FOLDER "mbed/3rdparty")
    endif()
endforeach()
foreach(_target uv uv_a)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES FOLDER "libuv")
    endif()
endforeach()
foreach(_target juice juice-static)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES FOLDER "libjuice")
    endif()
endforeach()
foreach(_target kcp)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES FOLDER "kcp")
    endif()
endforeach()
