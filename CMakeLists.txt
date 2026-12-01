cmake_minimum_required(VERSION 3.10)
project(tcp_gateway LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

add_executable(gateway src/main.cpp)
target_link_libraries(gateway PRIVATE Threads::Threads)
target_compile_options(gateway PRIVATE -Wall -Wextra)
