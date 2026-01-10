#!/bin/bash

# =========================================================
# RoCQ Full Benchmark Suite (Linux Optimized)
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
BIN="./build/rocq_benchmark"

if [ ! -f "$BIN" ]; then
    echo "Error: Executable not found."
    exit 1
fi

echo ">>> Compilation Successful."
echo ">>> Starting Benchmarks..."
echo ""

# ---------------------------------------------------------
# Exp 1: Multi-Scale Dimension Test
# ---------------------------------------------------------
echo ">>> Running Exp 1: Dimension Test (Multi-Scale)..."
CSV1="1_dimension_multi.csv"
$BIN dim_multi > $CSV1
echo "   [Done] Saved to $CSV1"

# ---------------------------------------------------------
# Exp 2: Multi-Scale Dominance Test
# ---------------------------------------------------------
echo ">>> Running Exp 2: Dominance Test (Multi-Scale)..."
CSV2="2_dominance_multi.csv"
$BIN dom_multi > $CSV2
echo "   [Done] Saved to $CSV2"

# ---------------------------------------------------------
# Exp 3: Update Latency Comparison
# ---------------------------------------------------------
echo ">>> Running Exp 3: Update Latency (Insert vs Delete)..."
CSV3="3_update_latency.csv"
$BIN upd_comp > $CSV3
echo "   [Done] Saved to $CSV3"

# ---------------------------------------------------------
# Exp 4: Robustness - Re-insertion
# ---------------------------------------------------------
echo ">>> Running Exp 4: Robustness (Re-insertion)..."
CSV4="4_rob_reinsertion.csv"
$BIN rob_dup > $CSV4
echo "   [Done] Saved to $CSV4"

# ---------------------------------------------------------
# Exp 5: Robustness - Invalid Deletion
# ---------------------------------------------------------
echo ">>> Running Exp 5: Robustness (Invalid Deletion)..."
CSV5="5_rob_invalid_del.csv"
$BIN rob_inv > $CSV5
echo "   [Done] Saved to $CSV5"

# ---------------------------------------------------------
# Exp 6: Efficiency - Valid Deletion
# ---------------------------------------------------------
echo ">>> Running Exp 6: Efficiency (Valid Deletion)..."
CSV6="6_efficiency_valid_del.csv"
$BIN rob_val > $CSV6
echo "   [Done] Saved to $CSV6"

echo ""
echo "========================================================="
echo "All benchmarks finished successfully."
echo "========================================================="