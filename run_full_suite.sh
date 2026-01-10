#!/bin/bash

# =========================================================
# lrdse Full Benchmark Suite (Linux Optimized + CPU Binding)
# =========================================================

# 1. 编译阶段
echo ">>> [Compiling] ..."
# 清理旧构建
if [ -d "build" ]; then
    rm -rf build
fi
mkdir build
cd build

# 配置 CMake (Release模式)
cmake -DCMAKE_BUILD_TYPE=Release .. > /dev/null
if [ $? -ne 0 ]; then
    echo "Error: CMake configuration failed."
    exit 1
fi

# 多核编译 (自动检测核心数)
make -j$(nproc) > /dev/null
if [ $? -ne 0 ]; then
    echo "Error: Compilation failed."
    exit 1
fi

cd ..
BIN="./build/lrdse_benchmark"

if [ ! -f "$BIN" ]; then
    echo "Error: Executable not found."
    exit 1
fi

# =========================================================
# 核心修改点：定义运行命令，绑定 CPU 核心
# taskset -c 0-3 表示强制使用 CPU 0,1,2,3 (前提是虚拟机至少有4核)
# 这样能极大减少系统调度带来的微秒级延迟抖动
# =========================================================
RUN_CMD="taskset -c 0-3 $BIN"

echo ">>> Compilation Successful."
echo ">>> Starting Benchmarks using: $RUN_CMD"
echo ""

# ---------------------------------------------------------
# Exp 1: Multi-Scale Dimension Test
# ---------------------------------------------------------
echo ">>> Running Exp 1: Dimension Test (Multi-Scale)..."
CSV1="1_dimension_multi.csv"
$RUN_CMD dim_multi > $CSV1  # 修改：使用 $RUN_CMD 替代 $BIN
echo "   [Done] Saved to $CSV1"

# ---------------------------------------------------------
# Exp 2: Multi-Scale Dominance Test
# ---------------------------------------------------------
echo ">>> Running Exp 2: Dominance Test (Multi-Scale)..."
CSV2="2_dominance_multi.csv"
$RUN_CMD dom_multi > $CSV2
echo "   [Done] Saved to $CSV2"

# ---------------------------------------------------------
# Exp 3: Update Latency Comparison
# ---------------------------------------------------------
echo ">>> Running Exp 3: Update Latency (Insert vs Delete)..."
CSV3="3_update_latency.csv"
$RUN_CMD upd_comp > $CSV3
echo "   [Done] Saved to $CSV3"

# ---------------------------------------------------------
# Exp 4: Robustness - Re-insertion
# ---------------------------------------------------------
echo ">>> Running Exp 4: Robustness (Re-insertion)..."
CSV4="4_rob_reinsertion.csv"
$RUN_CMD rob_dup > $CSV4
echo "   [Done] Saved to $CSV4"

# ---------------------------------------------------------
# Exp 5: Robustness - Invalid Deletion
# ---------------------------------------------------------
echo ">>> Running Exp 5: Robustness (Invalid Deletion)..."
CSV5="5_rob_invalid_del.csv"
$RUN_CMD rob_inv > $CSV5
echo "   [Done] Saved to $CSV5"

# ---------------------------------------------------------
# Exp 6: Efficiency - Valid Deletion
# ---------------------------------------------------------
echo ">>> Running Exp 6: Efficiency (Valid Deletion)..."
CSV6="6_efficiency_valid_del.csv"
$RUN_CMD rob_val > $CSV6
echo "   [Done] Saved to $CSV6"

echo ""
echo "========================================================="
echo "All benchmarks finished successfully."
echo "========================================================="