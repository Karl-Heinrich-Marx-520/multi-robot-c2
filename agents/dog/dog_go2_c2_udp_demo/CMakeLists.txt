cmake_minimum_required(VERSION 3.21)
project(go2_c2_dog_demo LANGUAGES CXX)

set(BUILD_TESTING OFF CACHE BOOL "Build upstream tests")
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../.." upstream EXCLUDE_FROM_ALL)
add_executable(c2_dog_demo dog.cpp)
target_link_libraries(c2_dog_demo PRIVATE c2_io c2_project_options)
set_target_properties(c2_dog_demo PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
