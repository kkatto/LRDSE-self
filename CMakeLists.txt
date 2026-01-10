cmake_minimum_required(VERSION 3.10)
project(LRDSE_Density_HighPerf)

set(CMAKE_CXX_STANDARD 17)
# 核心优化：
# -O3: 最高级优化
# -march=native: 使用当前 CPU 的所有指令集 (AVX2/AVX-512/AES-NI)
# -pthread: Linux 多线程支持
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -march=native -pthread -Wall")

# 查找 OpenMP (用于 Server 并行检索)
find_package(OpenMP REQUIRED)
if(OpenMP_CXX_FOUND)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${OpenMP_CXX_FLAGS}")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${OpenMP_CXX_FLAGS}")
endif()

# 查找 OpenSSL (用于 AES/HMAC)
find_package(OpenSSL REQUIRED)

include_directories(src)
include_directories(${OPENSSL_INCLUDE_DIR})

set(SOURCES
    src/main.cpp
)

add_executable(lrdse_benchmark ${SOURCES})

# 链接库：OpenSSL, OpenMP, pthread, dl
target_link_libraries(lrdse_benchmark OpenSSL::SSL OpenSSL::Crypto OpenMP::OpenMP_CXX pthread dl)