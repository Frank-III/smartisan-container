cmake_minimum_required(VERSION 3.22)
project(smtrt LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(smtrt
    src/main.cc
    src/loader.cc
    src/arena.cc
    src/vfs.cc
    src/netlink.cc
    src/binder.cc
    src/props.cc
    src/sys.cc
    src/seccomp.cc
    src/init.cc
    src/raw_syscall.S
)

target_include_directories(smtrt PRIVATE src)

target_compile_options(smtrt PRIVATE
    -O2
    -Wall -Wextra -Wno-unused-parameter
    -fno-exceptions -fno-rtti
    -fPIE
)

target_link_options(smtrt PRIVATE
    -pie
    -Wl,-z,noexecstack
    -Wl,-z,max-page-size=16384
)

if(ANDROID)
    target_link_libraries(smtrt PRIVATE log)
else()
    target_link_libraries(smtrt PRIVATE pthread)
endif()
