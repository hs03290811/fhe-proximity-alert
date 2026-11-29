cmake_minimum_required(VERSION 3.24)
project(proximity_alert VERSION 0.1.0 LANGUAGES C CXX)

include(FetchContent)
find_package(Threads REQUIRED)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(BUILD_UNITTESTS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC ON CACHE BOOL "" FORCE)
set(BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(GIT_SUBMOD_AUTO OFF CACHE BOOL "" FORCE)
set(WITH_OPENMP OFF CACHE BOOL "" FORCE)
set(WITH_MALLOC_TUNING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(openfhe
    GIT_REPOSITORY https://github.com/openfheorg/openfhe-development.git
    GIT_TAG v1.6.1 GIT_SHALLOW TRUE GIT_SUBMODULES third-party/cereal
    SOURCE_SUBDIR unused)
FetchContent_Declare(json
    URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
    SOURCE_SUBDIR unused)
FetchContent_Declare(httplib
    URL https://codeload.github.com/yhirose/cpp-httplib/tar.gz/refs/tags/v0.23.1
    SOURCE_SUBDIR unused)
FetchContent_Declare(geodesic
    URL https://codeload.github.com/geographiclib/geographiclib-c/tar.gz/refs/tags/v2.2
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(openfhe json httplib geodesic)
add_subdirectory("${openfhe_SOURCE_DIR}" "${openfhe_BINARY_DIR}" EXCLUDE_FROM_ALL)

add_library(proximity_data STATIC src/data.cpp "${geodesic_SOURCE_DIR}/src/geodesic.c")
target_include_directories(proximity_data SYSTEM PUBLIC "${json_SOURCE_DIR}/include"
    "${geodesic_SOURCE_DIR}/src")
target_include_directories(proximity_data PUBLIC src)
add_library(proximity_protocol STATIC src/protocol.cpp src/crypto.cpp src/evaluation.cpp)
target_include_directories(proximity_protocol SYSTEM PUBLIC
    "${openfhe_SOURCE_DIR}/src/binfhe/include"
    "${openfhe_SOURCE_DIR}/src/core/include"
    "${openfhe_SOURCE_DIR}/third-party/cereal/include"
    "${openfhe_BINARY_DIR}/src/core")
target_link_libraries(proximity_protocol PUBLIC proximity_data OPENFHEbinfhe_static Threads::Threads)
add_executable(proximity_generate src/generate.cpp)
target_link_libraries(proximity_generate PRIVATE proximity_data)
add_executable(proximity_victim src/victim.cpp)
target_link_libraries(proximity_victim PRIVATE proximity_protocol)
add_executable(proximity_server src/server.cpp)
target_include_directories(proximity_server SYSTEM PRIVATE "${httplib_SOURCE_DIR}")
target_link_libraries(proximity_server PRIVATE proximity_protocol)
add_executable(proximity_verify src/verify.cpp)
target_link_libraries(proximity_verify PRIVATE proximity_protocol)
foreach(target proximity_data proximity_protocol proximity_generate proximity_victim proximity_server proximity_verify)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
endforeach()
