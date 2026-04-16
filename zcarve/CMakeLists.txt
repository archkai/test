cmake_minimum_required(VERSION 3.20...3.30)
project(ZCarve VERSION 0.1.0 LANGUAGES CXX)

# 强制使用 C++20 标准
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Windows 特定配置
if(WIN32)
    add_definitions(-DUNICODE -D_UNICODE)
    add_definitions(-DNOMINMAX)
    add_compile_options(/utf-8)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

file(GLOB_RECURSE CORE_SOURCES
    "src/disk/*.cpp"
    "src/zfs/*.cpp"
)
file(GLOB_RECURSE CORE_HEADERS
    "src/disk/*.h"
    "src/zfs/*.h"
)

include(FetchContent)

FetchContent_Declare(
    lz4
    GIT_REPOSITORY https://github.com/lz4/lz4.git
    GIT_TAG        v1.9.4
    SOURCE_SUBDIR  build/cmake
)
set(LZ4_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LZ4_BUILD_LEGACY_LZ4C OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(lz4)

FetchContent_Declare(
    zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG        v1.5.5
    SOURCE_SUBDIR  build/cmake
)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(zstd)

add_library(zcarve_core STATIC ${CORE_SOURCES} ${CORE_HEADERS})
target_include_directories(zcarve_core PUBLIC 
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${lz4_SOURCE_DIR}/lib
    ${zstd_SOURCE_DIR}/lib
)
target_link_libraries(zcarve_core PUBLIC lz4_static libzstd_static)

add_executable(zcarve_cli src/main.cpp)
target_link_libraries(zcarve_cli PRIVATE zcarve_core)

FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.90.4-docking
)
FetchContent_MakeAvailable(imgui)

set(IMGUI_DIR ${imgui_SOURCE_DIR})
set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)

file(GLOB_RECURSE GUI_SOURCES "src/gui/*.cpp" "src/gui/*.h")

add_executable(zcarve_gui WIN32 ${GUI_SOURCES} ${IMGUI_SOURCES})

target_include_directories(zcarve_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)

target_link_libraries(zcarve_gui PRIVATE
    zcarve_core
    d3d11
    d3dcompiler
    dxgi
)

# 物证鉴定专用工具
add_executable(zfs_collector src/tools/remote_collector.cpp)
target_link_libraries(zfs_collector PRIVATE zcarve_core)
