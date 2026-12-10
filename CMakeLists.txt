cmake_minimum_required(VERSION 3.20)
project(HybridCacheManager LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com
    GIT_TAG v1.91.5
)
FetchContent_MakeAvailable(imgui)

add_executable(CacheManager WIN32
    app/main.cpp
    app/resource.rc
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
)

target_include_directories(CacheManager PRIVATE
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    shared
)

target_link_libraries(CacheManager PRIVATE d3d11 dxgi advapi32 shell32)
