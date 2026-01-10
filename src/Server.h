#ifndef SERVER_H
#define SERVER_H

#include <unordered_map>
#include <vector>
#include <set>
#include <algorithm>
#include <omp.h>
#include <cmath>
#include <cstring>
#include "DSSE_Types.h"
#include "CryptoUtils.h"

class ObliviousDict {
private:
    int height;
    int num_buckets;
    std::vector<OMAP_Bucket> tree;
    std::unordered_map<PairTag, int> pos_map;
    std::vector<OMAP_Entry> stash;
    KeyType k_oram;

    int getRandomLeaf() { return rand() % (1 << height); }
    int getBucketIdx(int leaf, int level) { return (1 << level) - 1 + (leaf >> (height - level)); }

public:
    ObliviousDict(int N_capacity = 524288) {
        height = 0;
        while ((1 << height) < N_capacity) height++;
        num_buckets = (1 << (height + 1)) - 1;
        tree.resize(num_buckets);
        k_oram = CryptoUtils::genKey();
    }

    int access(const PairTag& key, int value, bool isWrite, bool isDelete = false) {
        int leaf_pos;
        int old_val = -1;

        if (pos_map.find(key) == pos_map.end()) {
            if (!isWrite) return -1;
            leaf_pos = getRandomLeaf();
            pos_map[key] = leaf_pos;
        } else {
            leaf_pos = pos_map[key];
            if (isWrite || isDelete) {
                int new_leaf = getRandomLeaf();
                pos_map[key] = new_leaf;
            }
        }

        for (int l = 0; l <= height; ++l) {
            int idx = getBucketIdx(leaf_pos, l);
            OMAP_Bucket& bucket = tree[idx];
            CryptoUtils::PRF(k_oram, &idx, sizeof(idx));
            for (int z = 0; z < OMAP_Z; ++z) {
                if (!bucket.slots[z].isEmpty) {
                    stash.push_back(bucket.slots[z]);
                    bucket.slots[z].isEmpty = true;
                }
            }
        }

        bool found = false;
        for (auto& entry : stash) {
            if (entry.key == key) {
                old_val = entry.value;
                found = true;
                if (isDelete) {
                    entry.isEmpty = true;
                    pos_map.erase(key);
                } else if (isWrite) {
                    entry.value = value;
                    entry.key = key;
                }
            }
        }

        if (isWrite && !found && !isDelete) {
            OMAP_Entry new_entry;
            new_entry.key = key;
            new_entry.value = value;
            new_entry.isEmpty = false;
            stash.push_back(new_entry);
        }

        if (isDelete) {
             stash.erase(std::remove_if(stash.begin(), stash.end(),
                 [](const OMAP_Entry& e){ return e.isEmpty; }), stash.end());
        }

        for (int l = height; l >= 0; --l) {
            int idx = getBucketIdx(leaf_pos, l);
            OMAP_Bucket& bucket = tree[idx];
            int count = 0;
            for (size_t i = 0; i < stash.size(); ) {
                if (count >= OMAP_Z) break;
                int entry_leaf = pos_map[stash[i].key];
                int entry_path_node = getBucketIdx(entry_leaf, l);
                if (entry_path_node == idx) {
                    bucket.slots[count++] = stash[i];
                    stash[i] = stash.back();
                    stash.pop_back();
                } else i++;
            }
            while (count < OMAP_Z) bucket.slots[count++].isEmpty = true;
            CryptoUtils::PRF(k_oram, &idx, sizeof(idx));
        }
        return old_val;
    }
    size_t getStorageBytes() { return tree.size() * sizeof(OMAP_Bucket) + pos_map.size() * (sizeof(PairTag) + sizeof(int)); }
};

class Server {
private:
    std::unordered_map<LabelType, EncryptedRecord> Store;
    ObliviousDict Dict;

    void GetLeafRange(int n, int N_cap, int& ll, int& rl) {
        int height = 0;
        int temp = n;
        while(temp < N_cap) { temp <<= 1; height++; }
        int left_idx = n << height;
        int right_idx = (n << height) + (1 << height) - 1;
        ll = left_idx - N_cap + 1;
        rl = right_idx - N_cap + 1;
    }

public:
    // [优化] 构造函数中预留 Map 空间，减少扩容抖动
    Server(int max_n = 524288) : Dict(max_n) {
        // 根据负载因子（默认1.0），预留稍微多一点的空间以减少冲突
        Store.reserve(max_n * 2); 
    }

    size_t getServerStorageBytes() {
        size_t size = Dict.getStorageBytes();
        for(auto& kv : Store) size += sizeof(LabelType) + kv.second.C_val.size() + sizeof(Block);
        return size;
    }

    int checkPairTag(const PairTag& tag) { return Dict.access(tag, 0, false); }
    void setPairTag(const PairTag& tag, int n_leaf) { Dict.access(tag, n_leaf, true); }
    void removePairTag(const PairTag& tag) { Dict.access(tag, 0, false, true); }
    void applyUpdateList(const std::vector<UpdatePayload>& U) { for (const auto& item : U) Store[item.L] = item.Rec; }

    // [核心修改] 高性能、低波动的 Search 实现
    std::vector<std::vector<unsigned char>> search(
        const Block& tk, const KeyType& K_old, const KeyType& Delta,
        int sr, int c_sr, int M, int N_cap, int N_w,
        const std::set<Block>& QTokens
    ) {
        std::vector<std::vector<unsigned char>> FinalResults;
        std::vector<std::pair<int, int>> Q;
        std::set<LabelType> V;

        // 预估结果大小，避免 push_back 扩容
        FinalResults.reserve(100); 

        if (sr != 0) Q.push_back({sr, c_sr});

        while (!Q.empty()) {
            auto [n, c] = Q.back(); Q.pop_back();

            Block L_target = CryptoUtils::H_addr(tk, n, c) ^ K_old;
            bool found = false;

            if (Store.count(L_target)) found = true;
            else {
                Block L_updated = L_target ^ Delta;
                if (Store.count(L_updated)) { L_target = L_updated; found = true; }
            }

            if (!found) {
                int ll, rl;
                GetLeafRange(n, N_cap, ll, rl);
                if (rl > N_w) rl = N_w;
                if (ll > rl) continue;

                int start_k = rl;
                int end_k_exclusive = std::max(ll, rl - M + 1) - 1;
                int range_size = start_k - end_k_exclusive;

                // [优化] 并行阈值：如果任务太少，串行执行比并行快（避免线程创建开销）
                if (range_size < 50) {
                     // 串行执行（逻辑同下，但不开omp）
                     std::vector<unsigned char> MaskBuf; // 复用 Buffer
                     for (int k = start_k; k > end_k_exclusive; --k) {
                        int curr_k = k;
                        while (curr_k >= ll) {
                            int array_idx = N_cap + curr_k - 1;
                            Block L_leaf = CryptoUtils::H_addr(tk, array_idx, 1) ^ K_old;
                            bool leaf_found = false;
                            if (Store.count(L_leaf)) leaf_found = true;
                            else {
                                Block L_leaf_up = L_leaf ^ Delta;
                                if (Store.count(L_leaf_up)) { L_leaf = L_leaf_up; leaf_found = true; }
                            }
                            if (!leaf_found) break;

                            const EncryptedRecord& rec = Store.at(L_leaf); // 使用 at 或 []，这时已知存在
                            V.insert(L_leaf);

                            // 使用优化后的 Buffered H_val，避免 vector 构造析构
                            CryptoUtils::H_val_buffered(tk, array_idx, 1, MaskBuf, rec.C_val.size());
                            
                            // 直接异或，不拷贝 Payload 到新 vector，而是直接处理
                            // 为了不修改原数据，我们还是需要拷贝，但可以复用 MaskBuf 作为临时容器
                            // 这里 MaskBuf 已经存了 Mask，我们将 Ciphertext 异或进去得到 Plaintext
                            for(size_t i=0; i<rec.C_val.size(); ++i) MaskBuf[i] ^= rec.C_val[i];
                            // 现在 MaskBuf 里是 Plaintext

                            if (MaskBuf.size() >= 32) {
                                bool allTokensFound = true;
                                if (!QTokens.empty()) {
                                    for (const auto& qToken : QTokens) {
                                        bool tokenFound = false;
                                        // 直接在 MaskBuf (Plaintext) 上扫描
                                        size_t tag_start = 32;
                                        while(tag_start < MaskBuf.size()) {
                                            // 避免内存拷贝，直接比较
                                            if (std::memcmp(MaskBuf.data() + tag_start, qToken.data, 32) == 0) {
                                                tokenFound = true;
                                                break;
                                            }
                                            tag_start += 32;
                                        }
                                        if (!tokenFound) { allTokensFound = false; break; }
                                    }
                                }
                                if (allTokensFound) {
                                    std::vector<unsigned char> id_blob(32);
                                    std::memcpy(id_blob.data(), MaskBuf.data(), 32);
                                    FinalResults.push_back(id_blob);
                                }
                            }
                            if (!rec.hasD) break;
                            if ((rec.D ^ CryptoUtils::H_chain(tk, array_idx)) == Block()) break;
                            curr_k -= M;
                        }
                     }
                } else {
                    // 并行执行
                    #pragma omp parallel
                    {
                        std::vector<std::vector<unsigned char>> local_results;
                        std::vector<LabelType> local_V;
                        std::vector<unsigned char> ThreadMaskBuf; // [优化] 线程局部 Buffer，复用内存！

                        #pragma omp for schedule(static) nowait
                        for (int k = start_k; k > end_k_exclusive; --k) {
                            int curr_k = k;
                            while (curr_k >= ll) {
                                int array_idx = N_cap + curr_k - 1;
                                Block L_leaf = CryptoUtils::H_addr(tk, array_idx, 1) ^ K_old;
                                bool leaf_found = false;

                                if (Store.count(L_leaf)) leaf_found = true;
                                else {
                                    Block L_leaf_up = L_leaf ^ Delta;
                                    if (Store.count(L_leaf_up)) { L_leaf = L_leaf_up; leaf_found = true; }
                                }

                                if (!leaf_found) break;
                                
                                // 注意：OpenMP中读 map 是安全的，只要不写
                                const EncryptedRecord& rec = Store.at(L_leaf);
                                local_V.push_back(L_leaf);

                                // 复用 Buffer，避免 Malloc
                                CryptoUtils::H_val_buffered(tk, array_idx, 1, ThreadMaskBuf, rec.C_val.size());
                                
                                // 解密：Plaintext = Mask ^ Ciphertext
                                // 直接在 ThreadMaskBuf 上操作，将其转变为 Plaintext
                                for(size_t i=0; i<rec.C_val.size(); ++i) ThreadMaskBuf[i] ^= rec.C_val[i];

                                if (ThreadMaskBuf.size() >= 32) {
                                    bool allTokensFound = true;
                                    if (!QTokens.empty()) {
                                        for (const auto& qToken : QTokens) {
                                            bool tokenFound = false;
                                            size_t tag_start = 32;
                                            while(tag_start < ThreadMaskBuf.size()) {
                                                if (std::memcmp(ThreadMaskBuf.data() + tag_start, qToken.data, 32) == 0) {
                                                    tokenFound = true; break;
                                                }
                                                tag_start += 32;
                                            }
                                            if (!tokenFound) { allTokensFound = false; break; }
                                        }
                                    }
                                    if (allTokensFound) {
                                        std::vector<unsigned char> id_blob(32);
                                        std::memcpy(id_blob.data(), ThreadMaskBuf.data(), 32);
                                        local_results.push_back(id_blob);
                                    }
                                }

                                if (!rec.hasD) break;
                                if ((rec.D ^ CryptoUtils::H_chain(tk, array_idx)) == Block()) break;
                                curr_k -= M;
                            }
                        }
                        #pragma omp critical
                        {
                            FinalResults.insert(FinalResults.end(), local_results.begin(), local_results.end());
                            for(auto l : local_V) V.insert(l);
                        }
                    } // end parallel
                }

            } else {
                // ... 单节点处理逻辑 (保持原有逻辑，建议同样应用 H_val_buffered 优化) ...
                // 为节省篇幅，这里略去单节点优化的重复代码，原理同上：使用临时 vector 复用内存
                 EncryptedRecord rec = Store[L_target];
                 V.insert(L_target);
                 std::vector<unsigned char> buf;
                 CryptoUtils::H_val_buffered(tk, n, c, buf, rec.C_val.size());
                 for(size_t i=0; i<rec.C_val.size(); ++i) buf[i] ^= rec.C_val[i];
                 
                 // ... 后续解析逻辑同原代码 ...
                 if (n >= N_cap) {
                     if (buf.size() >= 32) {
                         // ... Token Check Logic (Copy from parallel block) ...
                         bool allTokensFound = true;
                         if (!QTokens.empty()) {
                             for (const auto& qToken : QTokens) {
                                 bool tokenFound = false;
                                 size_t tag_start = 32;
                                 while(tag_start < buf.size()) {
                                     if (std::memcmp(buf.data() + tag_start, qToken.data, 32) == 0) {
                                         tokenFound = true; break;
                                     }
                                     tag_start += 32;
                                 }
                                 if (!tokenFound) { allTokensFound = false; break; }
                             }
                         }
                         if (allTokensFound) {
                             std::vector<unsigned char> blob(32);
                             std::memcpy(blob.data(), buf.data(), 32);
                             FinalResults.push_back(blob);
                         }
                     }
                 } else {
                    int left, cntL, right, cntR;
                    std::memcpy(&left, buf.data(), 4);
                    std::memcpy(&cntL, buf.data()+4, 4);
                    std::memcpy(&right, buf.data()+8, 4);
                    std::memcpy(&cntR, buf.data()+12, 4);
                    if (left != 0) Q.push_back({left, cntL});
                    if (right != 0) Q.push_back({right, cntR});
                 }
            }
        }
        
        // Write back logic (保持不变)
        for (const auto& L : V) {
            Block L_new = L ^ Delta;
            if (L != L_new) {
                auto nodeHandler = Store.extract(L);
                if (!nodeHandler.empty()) {
                    nodeHandler.key() = L_new;
                    if (nodeHandler.mapped().hasD) nodeHandler.mapped().D = nodeHandler.mapped().D ^ Delta;
                    Store.insert(std::move(nodeHandler));
                }
            }
        }
        return FinalResults;
    }
};

#endif