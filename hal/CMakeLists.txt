cmake_minimum_required(VERSION 3.22)
project(smt_hal LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(smt-composer smt_composer.cc)
target_include_directories(smt-composer PRIVATE .)
target_compile_options(smt-composer PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter -fno-exceptions -fno-rtti -fPIE)
target_link_options(smt-composer PRIVATE -pie -Wl,-z,noexecstack)
if(NOT ANDROID)
    target_link_libraries(smt-composer PRIVATE pthread)
endif()
