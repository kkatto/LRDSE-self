/**
 * LRDSE Experiment: Ultra-Stable Benchmark (Median Filter)
 * Output: lrdse_benchmark_final.csv
 * Logic: Batch=1000, Run 20 times per point, keep middle 10.
 */

 /**
  * g++ local_ver.cpp -o local_ver -lssl -lcrypto -O3
  * ./local_ver
  */

#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <iomanip>
#include <numeric>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <openssl/evp.h>
#include <openssl/hmac.h>

// --- 实验参数 ---
const int CHAIN_LENGTH = 5;       // 密钥链长度 L=5
const int BATCH_SIZE = 1000;      // 批处理大小
const int EXPERIMENT_ROUNDS = 10; // X轴 1-10
const int SMOOTHING_SAMPLES = 20; // 强力平滑：每个点跑20次
const int TRIM_COUNT = 5;         // 掐头去尾：去掉最快5次和最慢5次，取中间10次

const int KEY_SIZE = 16;

using Bytes = std::vector<unsigned char>;

void run_hmac_chain(const EVP_MD* md, const Bytes& initial_key, const std::vector<Bytes>& entropy_pool) {
    unsigned int len;
    Bytes k_curr = initial_key;
    Bytes output(EVP_MAX_MD_SIZE);
    for(int i = 0; i < CHAIN_LENGTH; ++i) {
        HMAC(md, k_curr.data(), k_curr.size(), 
             entropy_pool[i].data(), entropy_pool[i].size(), 
             output.data(), &len);
        if(len > KEY_SIZE) std::memcpy(k_curr.data(), output.data(), KEY_SIZE);
        else std::memcpy(k_curr.data(), output.data(), len);
    }
}

// 强力去噪函数
double measure_stable(const EVP_MD* md, const Bytes& key, const std::vector<Bytes>& pool) {
    std::vector<double> samples;
    samples.reserve(SMOOTHING_SAMPLES);
    
    // 1. 疯狂采样
    for(int s=0; s<SMOOTHING_SAMPLES; ++s) {
        auto start = std::chrono::high_resolution_clock::now();
        for (int b = 0; b < BATCH_SIZE; ++b) {
            run_hmac_chain(md, key, pool);
        }
        auto end = std::chrono::high_resolution_clock::now();
        samples.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }

    // 2. 排序
    std::sort(samples.begin(), samples.end());

    // 3. 掐头去尾 (取中间部分)
    double sum = 0.0;
    int count = 0;
    for(int i = TRIM_COUNT; i < SMOOTHING_SAMPLES - TRIM_COUNT; ++i) {
        sum += samples[i];
        count++;
    }
    
    return sum / count;
}

void benchmark_algo(std::ofstream& csv, std::string name, const EVP_MD* md) {
    Bytes key(KEY_SIZE, 0xAA);
    std::vector<Bytes> pool;
    for(int i=0; i<CHAIN_LENGTH; ++i) pool.push_back(Bytes(KEY_SIZE, 0x01+i));

    csv << name;
    std::cout << "Benchmarking " << name << " (Ultra Stable)... " << std::flush;
    
    for (int r = 1; r <= EXPERIMENT_ROUNDS; ++r) {
        double t = measure_stable(md, key, pool);
        csv << "," << std::fixed << std::setprecision(3) << t;
    }
    csv << "\n";
    std::cout << "Done." << std::endl;
}

int main() {
    std::ofstream csv("local_ver_final.csv");
    csv << "Algorithm";
    for(int i=1; i<=EXPERIMENT_ROUNDS; ++i) csv << "," << i;
    csv << "\n";

    benchmark_algo(csv, "HMAC-SHA1", EVP_sha1());
    benchmark_algo(csv, "HMAC-SHA256", EVP_sha256());
    benchmark_algo(csv, "HMAC-SHA512", EVP_sha512());
    benchmark_algo(csv, "HMAC-SHA3-256", EVP_sha3_256());
    benchmark_algo(csv, "HMAC-SHA3-512", EVP_sha3_512());

    csv.close();
    return 0;
}