cmake_minimum_required(VERSION 3.20)
project(HimoutoFX LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.4
    GIT_SHALLOW TRUE
)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.9
    GIT_SHALLOW TRUE
)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.12.0
    GIT_SHALLOW TRUE
)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(glfw nlohmann_json imgui googletest)
include(CTest)

find_package(OpenGL REQUIRED)

add_library(himouto_data src/data.cpp)
target_include_directories(himouto_data PUBLIC src)
target_link_libraries(himouto_data PUBLIC nlohmann_json::nlohmann_json winhttp)

if(BUILD_TESTING)
    add_executable(himouto_data_test "${CMAKE_SOURCE_DIR}/tests/data_test.cpp")
    target_link_libraries(himouto_data_test PRIVATE himouto_data GTest::gtest_main)
    add_test(NAME HimoutoDataTest COMMAND himouto_data_test)
endif()

find_package(OpenGL REQUIRED)

add_library(imgui
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_link_libraries(imgui PUBLIC glfw OpenGL::GL)

add_executable(himouto src/main.cpp)
target_link_libraries(himouto PRIVATE himouto_data imgui nlohmann_json::nlohmann_json winhttp)
target_compile_definitions(himouto PRIVATE DATA_DIR="${CMAKE_SOURCE_DIR}/data")
