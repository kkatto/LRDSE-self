#include <iostream>
#include <vector>
#include <chrono>
#include <string>
#include <cstdlib>
#include <cmath>
#include <numeric>
#include <algorithm>
#include <random>
#include <iomanip>
#include <omp.h> 

#include "Client.h"
#include "Server.h"

using namespace std;
using namespace std::chrono;

// 【优化】多次运行取平均值，消除抖动
// 增加采样次数到 50 次，以应对 10ms 级别的微小波动
double benchmark_search(Client& client, Server& server, const vector<KeywordType>& keywords) {
    int repeats = 50; // 增加测试次数
    int warmup = 5;   // 增加预热次数
    vector<double> times;
    times.reserve(repeats);
    
    // 预热 (让 CPU 缓存和 TLB 热身)
    for(int i=0; i<warmup; ++i) {
        client.conjunctiveSearch(server, keywords);
    }

    // 正式测试
    for(int i=0; i<repeats; ++i) {
        auto start = high_resolution_clock::now();
        auto res = client.conjunctiveSearch(server, keywords);
        auto end = high_resolution_clock::now();
        
        // 防止编译器优化掉搜索过程
        if(res.empty() && keywords.size() < 0) cerr << ""; 
        
        double ms = duration<double, milli>(end - start).count();
        times.push_back(ms);
    }

    // 排序
    sort(times.begin(), times.end());

    // 去掉最慢的 10% 和最快的 10% (抗脉冲干扰)
    int trim = repeats / 10; 
    double sum = 0;
    int count = 0;
    for(size_t i = trim; i < times.size() - trim; ++i) {
        sum += times[i];
        count++;
    }
    
    return sum / count;
}

int nextPow2(int n) {
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

// 辅助函数：根据阈值大小返回可读标签
string get_thresh_label(int t) {
    if (t <= 1) return "Always_Parallel";
    if (t >= 100000000) return "Always_Serial";
    return "Thresh_" + to_string(t);
}

// 【逻辑回滚】完全保留你原始的鲁棒性测试逻辑
// type 1: 生成已存在的 ID 进行重复插入 -> 验证系统去重能力
// type 2: 生成不存在的 ID 进行无效删除 -> 验证系统识别能力
// 【关键修改】修改了逻辑：total_size 是总操作数
// ratio 是噪声比例
// 真实数据量 = total_size * (1 - ratio%)
// 噪声数据量 = total_size * ratio%
// 【核心修复】根据 Type 严格区分 Valid 和 Noise 的计算逻辑
void run_mixed_ops(Client& client, Server& server, KeywordType kw, int size_param, int ratio, int type, std::mt19937& rng) {
    int valid_ops;
    int noise_ops;

    if (type == 1) { 
        // Type 1: Dup Insert (重复插入)
        // 逻辑：总操作数固定 = size_param
        // Total = Valid + Noise
        long long noise_l = (long long)size_param * ratio / 100;
        noise_ops = (int)noise_l;
        valid_ops = size_param - noise_ops;
    } else { 
        // Type 2: Inv Del (无效删除)
        // 逻辑：有效数据量固定 = size_param (即 "有效数据就是 sizes 中的数")
        // Noise 是额外的操作
        valid_ops = size_param;
        // 这里的 Noise 定义为 Valid 数量的百分比
        noise_ops = (long long)valid_ops * ratio / 100;
    }

    // 1. 插入有效数据
    for (int i = 0; i < valid_ops; ++i) {
        client.update(server, true, kw, (IDType)i, {kw});
    }

    // 2. 执行噪声操作
    if (type == 1) { // Dup Insert
        if (valid_ops > 0) {
            std::uniform_int_distribution<int> dist(0, valid_ops - 1);
            for (int i = 0; i < noise_ops; ++i) {
                IDType dup_id = (IDType)dist(rng);
                client.update(server, true, kw, dup_id, {kw});
            }
        }
    } else if (type == 2) { // Inv Del
        for (int i = 0; i < noise_ops; ++i) {
            // 生成肯定不存在的 ID
            IDType inv_id = (IDType)(valid_ops + 1000000 + i); 
            client.update(server, false, kw, inv_id);
        }
    }
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        cout << "Usage: ./lrdse_benchmark [mode]" << endl;
        return -1;
    }

    // 使用 C++11 随机数引擎，避免 rand() 在大数下的分布不均问题
    std::mt19937 rng(42);

    string mode = argv[1];
    int MAX_N = nextPow2(500000); 

    // Warm-up 全局预热
    {
        Server warm_server(1024); 
        Client warm_client(1024, 4); 
        warm_client.setup(warm_server);
        KeywordType w_warm = 99999;
        for(int i=0; i<100; ++i) warm_client.update(warm_server, true, w_warm, (IDType)i, {w_warm});
        benchmark_search(warm_client, warm_server, {w_warm});
    }

    // Exp 1: 联合查询
    if (mode == "dim_multi") {
        vector<int> base_sizes = {5000, 10000, 30000, 50000, 100000};
        vector<int> k_counts = {2, 4, 6, 8, 10};
        cout << "Base_Data_Size,Num_Keywords,Search_Time_ms" << endl;

        for (int base : base_sizes) {
            Server server(MAX_N); 
            Client client(MAX_N, 4); 
            client.setup(server);
            
            int max_k = 10;
            vector<KeywordType> keywords;
            for(int k=1; k<=max_k; ++k) keywords.push_back(1000+k);

            cerr << "\r[DimMulti] Setup " << base << " ... " << flush;
            // 串行安全填充，避免 Setup 阶段的竞争干扰内存布局
            for(int i=0; i<base; ++i) {
                for (auto kw : keywords) {
                     client.update(server, true, kw, (IDType)i, keywords);
                }
            }
            cerr << "Done.           " << endl;

            for (int k : k_counts) {
                vector<KeywordType> search_kws;
                for(int j=0; j<k; ++j) search_kws.push_back(keywords[j]);
                
                // 使用自动平均计时
                double avg_time = benchmark_search(client, server, search_kws);
                cout << base << "," << k << "," << avg_time << endl;
            }
        }
    }

    // Exp 2: 主导效应
    else if (mode == "dom_multi") {
        vector<int> small_sizes = {100, 500, 1000, 3000, 5000};
        vector<int> large_sizes = {10000, 30000, 50000, 70000, 90000, 100000};
        cout << "Small_Size,Large_Size,Search_Time_ms" << endl;

        for (int small : small_sizes) {
            for (int large : large_sizes) {
                Server server(MAX_N);
                Client client(MAX_N, 4); client.setup(server);
                KeywordType kw_s = 2001, kw_l = 2002;
                vector<KeywordType> both = {kw_s, kw_l};
                vector<KeywordType> just_l = {kw_l};

                cerr << "\r[DomMulti] Setup S=" << small << " L=" << large << " ... " << flush;
                for(int i=0; i<small; ++i) {
                     client.update(server, true, kw_s, (IDType)i, both);
                     client.update(server, true, kw_l, (IDType)i, both);
                }
                for(int i=small; i<large; ++i) {
                     client.update(server, true, kw_l, (IDType)i, just_l);
                }

                // 使用自动平均计时
                double avg_time = benchmark_search(client, server, {kw_s, kw_l});
                cout << small << "," << large << "," << avg_time << endl;
            }
        }
        cerr << endl;
    }

    // Exp 3: 增删延迟
    else if (mode == "upd_comp") {
        vector<int> db_sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        KeywordType kw = 3001;
        // 【优化】增大 Batch 大小以减少计时误差（原为 100）
        // 如果你的单次更新极快（微秒级），100次的总时间太短，容易受系统噪声影响
        int batch = 1000; 
        cout << "Op_Type,DB_Size,Time_us" << endl;

        for (int size : db_sizes) {
            Server server(MAX_N);
            Client client(MAX_N, 4); client.setup(server);

            cerr << "\r[UpdComp] Building " << size << "... " << flush;
            for(int i=0; i<size-batch; ++i) client.update(server, true, kw, (IDType)i, {kw});
            
            // 测试插入延迟
            auto start = high_resolution_clock::now();
            for(int i=size-batch; i<size; ++i) client.update(server, true, kw, (IDType)i, {kw});
            auto end = high_resolution_clock::now();
            cout << "Insert," << size << "," << duration<double, micro>(end - start).count() / batch << endl;

            // 测试删除延迟
            start = high_resolution_clock::now();
            for(int i=size-batch; i<size; ++i) client.update(server, false, kw, (IDType)i);
            end = high_resolution_clock::now();
            cout << "Delete," << size << "," << duration<double, micro>(end - start).count() / batch << endl;
        }
        cerr << endl;
    }

    // Exp 4: 鲁棒性 - 重复插入
    else if (mode == "rob_dup") {
        vector<int> ratios = {10, 30, 50, 70, 90};
        vector<int> sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        // 注意：CSV 表头现在包含 "Real_Items" 方便你核对逻辑
        cout << "Dup_Ratio,Total_Ops,Real_Items,Search_Time_ms" << endl;

        for (int ratio : ratios) {
            for (int size : sizes) {
                Server server(MAX_N);
                Client client(MAX_N, 4); client.setup(server);
                KeywordType kw = 4001;
                
                // 运行混合操作
                run_mixed_ops(client, server, kw, size, ratio, 1, rng);

                // 计算理论真实数据量，用于核对
                int real_count = size * (100 - ratio) / 100;

                // 显式刷新缓冲区
                cerr << "\r[RobDup] " << ratio << "% | Total " << size << " (Real " << real_count << ") ... " << flush;

                double avg_time = benchmark_search(client, server, {kw});
                
                // 输出结果，多加一列 Real_Items 以便分析
                cout << ratio << "%," << size << "," << avg_time << endl;
            }
        }
        cerr << endl;
    }

    // Exp 5: 鲁棒性 - 无效删除
    else if (mode == "rob_inv") {
        vector<int> ratios = {10, 30, 50, 70, 90};
        vector<int> sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        cout << "Inv_Ratio,Valid_Size,Search_Time_ms" << endl;

        for (int ratio : ratios) {
            for (int size : sizes) {
                Server server(MAX_N);
                Client client(MAX_N, 4); client.setup(server);
                KeywordType kw = 5001;
                
                run_mixed_ops(client, server, kw, size, ratio, 2, rng);

                int real_count = size * (100 - ratio) / 100;
                cerr << "\r[RobInv] " << ratio << "% | Total " << size << " (Real " << real_count << ") ... " << flush;

                double avg_time = benchmark_search(client, server, {kw});
                cout << ratio << "%," << size << "," << avg_time << endl;
            }
        }
    }

    // Exp 6: 效率 - 有效删除
    else if (mode == "rob_val") {
        vector<int> ratios = {10, 30, 50, 70, 90};
        vector<int> sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        // vector<int> ratios = {90};
        // vector<int> sizes = {100000};
        cout << "Val_Del_Ratio,Initial_Size,Search_Time_ms" << endl;

        // 初始化随机数生成器 (放在循环外，或者每次固定种子，保证可复现性)
        std::mt19937 rng(42); 

        for (int ratio : ratios) {
            for (int size : sizes) {
                // 【作用域隔离】确保每次循环内存彻底清空
                {
                    Server server(nextPow2(size));
                    Client client(nextPow2(size), 4); 
                    client.setup(server);
                    
                    KeywordType kw = 6001;
                    
                    // 1. 准备 ID 池并生成所有 ID
                    vector<IDType> all_ids(size);
                    std::iota(all_ids.begin(), all_ids.end(), 0); // 填充 0, 1, 2, ..., size-1

                    // 2. 【关键步骤】随机打乱 ID 顺序
                    // 这样后续删除的时候，就是在整个空间内均匀删除，而不是只删头部
                    std::shuffle(all_ids.begin(), all_ids.end(), rng);

                    cerr << "\r[RobVal] Ratio " << ratio << "% | Setup " << size << "... " << flush;
                    
                    // 3. 初始插入 (这里顺序插入没问题，因为我们要测试的是删除对结构的影响)
                    // 注意：虽然插入是顺序的 ID，但我们删除时会随机挑 ID
                    for(int i=0; i<size; ++i) {
                        // 注意：这里仍然插入 i，因为 all_ids 里的值也就是 0..size-1
                        client.update(server, true, kw, (IDType)i, {kw});
                    }
                    
                    // 4. 执行均匀随机删除
                    // 从打乱后的 all_ids 中取前 del_cnt 个 ID 进行删除
                    int del_cnt = (long long)size * ratio / 100;
                    
                    for(int i=0; i<del_cnt; ++i) {
                        // 取出乱序后的 ID
                        IDType id_to_delete = all_ids[i]; 
                        //cout << "乱序后的ID：" << id_to_delete << endl;

                        client.update(server, false, kw, id_to_delete);
                    }

                    // 5. 执行查询并计时
                    double avg_time = benchmark_search(client, server, {kw});
                    cout << ratio << "%," << size << "," << avg_time << endl;

                } // <--- 自动析构 server 和 client，内存归零
            }
        }
        cerr << endl;
    }

    // Exp 7: OpenMP 阈值测试
    if (mode == "exp_thresh") {
        // 设置不同的阈值进行对比
        // 0: 强制并行 (Always Parallel)
        // 5000: 低阈值
        // 10000: 默认阈值
        // 2147483647: 强制串行 (Always Serial, INT_MAX)
        vector<int> thresholds = {0, 5000, 10000, 20000, INT_MAX};
        
        // 扫描的数据量范围，重点关注 5000-20000 这个区间
        vector<int> scan_sizes = {2000, 5000, 8000, 10000, 12000, 15000, 20000, 50000};
        
        cout << "Threshold_Type,Data_Size,Search_Time_ms" << endl;

        for (int thresh : thresholds) {
            string label = get_thresh_label(thresh);
            
            for (int size : scan_sizes) {
                // 每次新建环境，保证纯净
                Server server(MAX_N);
                Client client(MAX_N, 4); 
                client.setup(server);
                
                // 【关键】设置本次实验的并行阈值
                server.setOmpThreshold(thresh);

                KeywordType kw = 7001;
                
                // 插入指定数量的数据 (这里全是真实数据，模拟 rob_dup 中的真实数据量)
                // 这样 search 时的 total_items 就等于 size
                for(int i=0; i<size; ++i) {
                    client.update(server, true, kw, (IDType)i, {kw});
                }

                cerr << "\r[ExpThresh] " << label << " | Size " << size << "... " << flush;

                double avg_time = benchmark_search(client, server, {kw});
                
                cout << label << "," << size << "," << avg_time << endl;
            }
        }
        cerr << endl;
    }

    return 0;
}