cmake_minimum_required(VERSION 3.22)
project(smtbridge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(smtbridge SHARED bridge.cc)
target_compile_options(smtbridge PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti)
target_link_options(smtbridge PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(smtbridge PRIVATE android log)
