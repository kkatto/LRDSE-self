#!/bin/bash

# =========================================================
# LRDSE Full Benchmark Suite (Performance Optimized)
# =========================================================

# --- 关键性能配置 (Performance Tuning) ---
# 1. 获取当前机器的核心数 (如果使用了 taskset，这里最好手动指定)
#    鉴于你使用了 taskset -c 0-3，我们强制设置为 4
CORE_COUNT=4

# 2. 强制 OpenMP 线程数等于核心数，防止线程争用
export OMP_NUM_THREADS=$CORE_COUNT

# 3. 绑定线程到核心，防止线程漂移导致缓存失效
export OMP_PROC_BIND=true
export OMP_PLACES=cores

# 4. 对于短任务(毫秒级)，让线程忙等待，减少操作系统调度延迟
export OMP_WAIT_POLICY=active

echo ">>> [System Config] Cores: $CORE_COUNT | OMP Threads: $OMP_NUM_THREADS | Binding: $OMP_PROC_BIND"

# ---------------------------------------------------------

echo ">>> [Compiling] ..."
# 清理旧构建
if [ -d "build" ]; then
    rm -rf build
fi
mkdir build
cd build

# 配置 CMake (Release模式 -O3)
cmake -DCMAKE_BUILD_TYPE=Release .. > /dev/null
if [ $? -ne 0 ]; then
    echo "Error: CMake configuration failed."
    exit 1
fi

# 多核编译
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

# 使用 taskset 绑定进程到前4个核 (0-3)
# 注意: 这里 taskset 和 OMP_NUM_THREADS=4 配合，达到最佳效果
RUN_CMD="taskset -c 0-3 $BIN"

echo ">>> Compilation Successful."
echo ">>> Starting Benchmarks using: $RUN_CMD"
echo ""

# # ---------------------------------------------------------
# # Exp 1: Multi-Scale Dimension Test
# # ---------------------------------------------------------
# echo ">>> Running Exp 1: Dimension Test (Multi-Scale)..."
# CSV1="1_dimension_multi.csv"
# $RUN_CMD dim_multi > $CSV1
# echo "   [Done] Saved to $CSV1"

# ---------------------------------------------------------
# Exp 2: Multi-Scale Dominance Test
# ---------------------------------------------------------
echo ">>> Running Exp 2: Dominance Test (Multi-Scale)..."
CSV2="2_dominance_multi.csv"
$RUN_CMD dom_multi > $CSV2
echo "   [Done] Saved to $CSV2"

# # ---------------------------------------------------------
# # Exp 3: Update Latency Comparison
# # ---------------------------------------------------------
# echo ">>> Running Exp 3: Update Latency (Insert vs Delete)..."
# CSV3="3_update_latency.csv"
# $RUN_CMD upd_comp > $CSV3
# echo "   [Done] Saved to $CSV3"

# # ---------------------------------------------------------
# # Exp 4: Robustness - Re-insertion
# # ---------------------------------------------------------
# echo ">>> Running Exp 4: Robustness (Re-insertion)..."
# CSV4="4_rob_reinsertion.csv"
# $RUN_CMD rob_dup > $CSV4
# echo "   [Done] Saved to $CSV4"

# # ---------------------------------------------------------
# # Exp 5: Robustness - Invalid Deletion
# # ---------------------------------------------------------
# echo ">>> Running Exp 5: Robustness (Invalid Deletion)..."
# CSV5="5_rob_invalid_del.csv"
# $RUN_CMD rob_inv > $CSV5
# echo "   [Done] Saved to $CSV5"

# # ---------------------------------------------------------
# # Exp 6: Efficiency - Valid Deletion
# # ---------------------------------------------------------
# echo ">>> Running Exp 6: Efficiency (Valid Deletion)..."
# CSV6="6_efficiency_valid_del.csv"
# $RUN_CMD rob_val > $CSV6
# echo "   [Done] Saved to $CSV6"

# # ---------------------------------------------------------
# # Exp 7: exp_thresh
# # ---------------------------------------------------------
# echo ">>> Running Exp 7: exp_thresh..."
# CSV7="7_exp_thresh.csv"
# $RUN_CMD exp_thresh > $CSV7
# echo "   [Done] Saved to $CSV7"

echo ""
echo "========================================================="
echo "All benchmarks finished successfully."
echo "========================================================="