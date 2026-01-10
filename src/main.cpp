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

int nextPow2(int n) {
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

// 进度条打印
void print_progress(int current, int total) {
    if (current % 5000 == 0 || current == total) {
        cout << "\r[Setup] Inserting: " << current << "/" << total << "   " << flush;
    }
}

void run_mixed_ops(Client& client, Server& server, KeywordType kw, int valid_base_size, int ratio, int type) {
    cout << " [Setup Mixed] Base size: " << valid_base_size << "... " << flush;
    for (int i = 0; i < valid_base_size; ++i) {
        client.update(server, true, kw, (IDType)i, {kw});
    }

    int noise_ops = (long long)valid_base_size * ratio / 100;
    cout << "Noise ops: " << noise_ops << "... " << flush;
    
    if (type == 1) { // Dup Insert
        for (int i = 0; i < noise_ops; ++i) {
            IDType dup_id = (IDType)(rand() % valid_base_size);
            client.update(server, true, kw, dup_id, {kw});
        }
    } else if (type == 2) { // Inv Del
        for (int i = 0; i < noise_ops; ++i) {
            IDType inv_id = (IDType)(valid_base_size + 1000000 + i); 
            client.update(server, false, kw, inv_id);
        }
    }
    cout << "Done." << endl;
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        cout << "Usage: ./rocq_benchmark [mode]" << endl;
        return -1;
    }

    // 【重要】固定随机种子，确保实验可复现，减少随机路径带来的性能波动
    srand(42);

    string mode = argv[1];
    int MAX_N = nextPow2(500000); 

    // Warm-up
    {
        Server warm_server(1024); 
        Client warm_client(1024, 4); 
        warm_client.setup(warm_server);
        KeywordType w_warm = 99999;
        for(int i=0; i<200; ++i) warm_client.update(warm_server, true, w_warm, (IDType)i, {w_warm});
        warm_client.conjunctiveSearch(warm_server, {w_warm});
    }

    // Exp 1: 联合查询
    if (mode == "dim_multi") {
        vector<int> base_sizes = {1000, 10000, 30000, 50000, 100000};
        vector<int> k_counts = {2, 4, 6, 8, 10};
        cout << "Base_Data_Size,Num_Keywords,Search_Time_ms" << endl;

        for (int base : base_sizes) {
            Server server(MAX_N); 
            Client client(MAX_N, 4); 
            client.setup(server);
            
            int max_k = 10;
            vector<KeywordType> keywords;
            for(int k=1; k<=max_k; ++k) keywords.push_back(1000+k);

            for(int i=0; i<base; ++i) {
                for (auto kw : keywords) {
                     client.update(server, true, kw, (IDType)i, keywords);
                }
                if ((i+1) % 1000 == 0) cerr << "\r[DimMulti] Setup: " << i+1 << "/" << base << flush;
            }
            cerr << "\r[DimMulti] Setup: Done!            " << endl;

            for (int k : k_counts) {
                vector<KeywordType> search_kws;
                for(int j=0; j<k; ++j) search_kws.push_back(keywords[j]);

                auto start = high_resolution_clock::now();
                client.conjunctiveSearch(server, search_kws);
                auto end = high_resolution_clock::now();
                double time = duration<double, milli>(end - start).count();

                cout << base << "," << k << "," << time << endl;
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
                cerr << "Done." << flush;

                auto start = high_resolution_clock::now();
                client.conjunctiveSearch(server, {kw_s, kw_l});
                auto end = high_resolution_clock::now();
                cout << small << "," << large << "," << duration<double, milli>(end - start).count() << endl;
            }
        }
        cerr << endl;
    }

    // Exp 3: 增删延迟
    else if (mode == "upd_comp") {
        vector<int> db_sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        KeywordType kw = 3001;
        int batch = 100;
        cout << "Op_Type,DB_Size,Time_us" << endl;

        for (int size : db_sizes) {
            Server server(MAX_N);
            Client client(MAX_N, 4); client.setup(server);

            cerr << "\r[UpdComp] Building " << size << "... " << flush;
            for(int i=0; i<size-batch; ++i) client.update(server, true, kw, (IDType)i, {kw});
            
            auto start = high_resolution_clock::now();
            for(int i=size-batch; i<size; ++i) client.update(server, true, kw, (IDType)i, {kw});
            auto end = high_resolution_clock::now();
            cout << "Insert," << size << "," << duration<double, micro>(end - start).count() / batch << endl;

            start = high_resolution_clock::now();
            for(int i=size-batch; i<size; ++i) client.update(server, false, kw, (IDType)i);
            end = high_resolution_clock::now();
            cout << "Delete," << size << "," << duration<double, micro>(end - start).count() / batch << endl;
        }
        cerr << endl;
    }

    // Exp 4: 鲁棒性 - 重复插入
    else if (mode == "rob_dup") {
        vector<int> ratios = {0, 20, 40, 60, 80};
        vector<int> sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        cout << "Dup_Ratio,Valid_Size,Search_Time_ms" << endl;

        for (int ratio : ratios) {
            for (int size : sizes) {
                Server server(MAX_N);
                Client client(MAX_N, 4); client.setup(server);
                KeywordType kw = 4001;
                run_mixed_ops(client, server, kw, size, ratio, 1);

                auto start = high_resolution_clock::now();
                client.conjunctiveSearch(server, {kw});
                auto end = high_resolution_clock::now();
                cout << ratio << "%," << size << "," << duration<double, milli>(end - start).count() << endl;
            }
        }
    }

    // Exp 5: 鲁棒性 - 无效删除
    else if (mode == "rob_inv") {
        vector<int> ratios = {0, 20, 40, 60, 80};
        vector<int> sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        cout << "Inv_Ratio,Valid_Size,Search_Time_ms" << endl;

        for (int ratio : ratios) {
            for (int size : sizes) {
                Server server(MAX_N);
                Client client(MAX_N, 4); client.setup(server);
                KeywordType kw = 5001;
                run_mixed_ops(client, server, kw, size, ratio, 2);

                auto start = high_resolution_clock::now();
                client.conjunctiveSearch(server, {kw});
                auto end = high_resolution_clock::now();
                cout << ratio << "%," << size << "," << duration<double, milli>(end - start).count() << endl;
            }
        }
    }

    // Exp 6: 效率 - 有效删除
    else if (mode == "rob_val") {
        vector<int> ratios = {0, 20, 40, 60, 80};
        vector<int> sizes = {10000, 20000, 40000, 60000, 80000, 100000};
        cout << "Val_Del_Ratio,Initial_Size,Search_Time_ms" << endl;

        for (int ratio : ratios) {
            for (int size : sizes) {
                Server server(MAX_N);
                Client client(MAX_N, 4); client.setup(server);
                KeywordType kw = 6001;
                
                cerr << "\r[RobVal] Setup " << size << " ratio " << ratio << "%... " << flush;
                for(int i=0; i<size; ++i) client.update(server, true, kw, (IDType)i, {kw});
                
                int del_cnt = (long long)size * ratio / 100;
                for(int i=0; i<del_cnt; ++i) client.update(server, false, kw, (IDType)i);

                auto start = high_resolution_clock::now();
                client.conjunctiveSearch(server, {kw});
                auto end = high_resolution_clock::now();
                cout << ratio << "%," << size << "," << duration<double, milli>(end - start).count() << endl;
            }
        }
        cerr << endl;
    }

    return 0;
}