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

# 包含头文件路径
include_directories(src)
include_directories(${OPENSSL_INCLUDE_DIR})
# 如果 relic 安装在非标准路径（如 /usr/local/include），可能需要取消下面注释
# include_directories(/usr/local/include) 

# ==========================================
# 修改点 1: 添加 KUPRF.cpp 和 common.cpp 到源文件列表
# ==========================================
set(SOURCES
    src/main.cpp
    src/KUPRF.cpp
    src/common.cpp
)

add_executable(lrdse_benchmark ${SOURCES})

# ==========================================
# 修改点 2: 链接 relic, gmpxx, gmp 库
# ==========================================
# KUPRF 依赖: relic (ECC), gmp/gmpxx (大数)
target_link_libraries(lrdse_benchmark 
    OpenSSL::SSL 
    OpenSSL::Crypto 
    OpenMP::OpenMP_CXX 
    pthread 
    dl
    relic   # 必须添加
    gmpxx   # 必须添加 (C++ wrapper for GMP)
    gmp     # 必须添加
)