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
    Server(int max_n = 524288) : Dict(max_n) {}

    size_t getServerStorageBytes() {
        size_t size = Dict.getStorageBytes();
        for(auto& kv : Store) size += sizeof(LabelType) + kv.second.C_val.size() + sizeof(Block);
        return size;
    }

    int checkPairTag(const PairTag& tag) { return Dict.access(tag, 0, false); }
    void setPairTag(const PairTag& tag, int n_leaf) { Dict.access(tag, n_leaf, true); }
    void removePairTag(const PairTag& tag) { Dict.access(tag, 0, false, true); }
    void applyUpdateList(const std::vector<UpdatePayload>& U) { for (const auto& item : U) Store[item.L] = item.Rec; }

    std::vector<std::vector<unsigned char>> search(
        const Block& tk, const KeyType& K_old, const KeyType& Delta,
        int sr, int c_sr, int M, int N_cap, int N_w,
        const std::set<Block>& QTokens
    ) {
        std::vector<std::vector<unsigned char>> FinalResults;
        std::vector<std::pair<int, int>> Q;
        std::set<LabelType> V;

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

                #pragma omp parallel
                {
                    std::vector<std::vector<unsigned char>> local_results;
                    std::vector<LabelType> local_V;

                    // 【核心修复1】：使用 schedule(static) 消除动态调度抖动
                    // 之前的 dynamic 导致了极大的性能波动和 Overhead
                    #pragma omp for schedule(static)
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
                            EncryptedRecord rec = Store[L_leaf];
                            local_V.push_back(L_leaf);

                            std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, array_idx, 1, rec.C_val.size());
                            std::vector<unsigned char> Payload = rec.C_val;
                            for(size_t i=0; i<Payload.size(); ++i) Payload[i] ^= Mask[i];

                            if (Payload.size() >= 32) {
                                // Extract ID
                                std::vector<unsigned char> c_data_blob(32);
                                std::memcpy(c_data_blob.data(), Payload.data(), 32);

                                // 【核心修复2】：正确的联合查询逻辑
                                // 检查：是否每一个 QToken 都在 Payload 中存在？
                                bool allTokensFound = true;
                                
                                // QTokens 是查询关键词集合 (除了 w1)
                                if (!QTokens.empty()) {
                                    // 提取 Payload 中的所有 Tag 到一个临时集合以便查找
                                    // 也可以线性扫描，鉴于 N 较小，线性扫描可能更快，但为了逻辑清晰用 Set 思想
                                    // 这里采用线性扫描检查: 对于每个 Token，检查是否存在于 Payload
                                    
                                    for (const auto& qToken : QTokens) {
                                        bool tokenFound = false;
                                        size_t tag_start = 32;
                                        while(tag_start < Payload.size()) {
                                            Block tag;
                                            std::memcpy(tag.data, Payload.data() + tag_start, 32);
                                            if (tag == qToken) {
                                                tokenFound = true;
                                                break;
                                            }
                                            tag_start += 32;
                                        }
                                        if (!tokenFound) {
                                            allTokensFound = false;
                                            break;
                                        }
                                    }
                                }

                                if (allTokensFound) local_results.push_back(c_data_blob);
                            }
                            if (!rec.hasD) break;
                            Block L_prev_raw = rec.D ^ CryptoUtils::H_chain(tk, array_idx);
                            if (L_prev_raw == Block()) break;
                            curr_k -= M;
                        }
                    }
                    #pragma omp critical
                    {
                        FinalResults.insert(FinalResults.end(), local_results.begin(), local_results.end());
                        for(auto l : local_V) V.insert(l);
                    }
                }
            } else {
                // ... Single Access Logic (Same fixes apply) ...
                EncryptedRecord rec = Store[L_target];
                V.insert(L_target);
                std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, n, c, rec.C_val.size());
                std::vector<unsigned char> Payload = rec.C_val;
                for(size_t i=0; i<Payload.size(); ++i) Payload[i] ^= Mask[i];

                if (n >= N_cap) {
                     if (Payload.size() >= 32) {
                         std::vector<unsigned char> c_data_blob(32);
                         std::memcpy(c_data_blob.data(), Payload.data(), 32);
                         
                         bool allTokensFound = true;
                         if (!QTokens.empty()) {
                             for (const auto& qToken : QTokens) {
                                 bool tokenFound = false;
                                 size_t tag_start = 32;
                                 while(tag_start < Payload.size()) {
                                     Block tag;
                                     std::memcpy(tag.data, Payload.data() + tag_start, 32);
                                     if (tag == qToken) { tokenFound = true; break; }
                                     tag_start += 32;
                                 }
                                 if (!tokenFound) { allTokensFound = false; break; }
                             }
                         }
                         if (allTokensFound) FinalResults.push_back(c_data_blob);
                     }
                } else {
                    int left, cntL, right, cntR;
                    std::memcpy(&left, Payload.data(), 4);
                    std::memcpy(&cntL, Payload.data()+4, 4);
                    std::memcpy(&right, Payload.data()+8, 4);
                    std::memcpy(&cntR, Payload.data()+12, 4);
                    if (left != 0) Q.push_back({left, cntL});
                    if (right != 0) Q.push_back({right, cntR});
                }
            }
        }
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