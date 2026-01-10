#ifndef SERVER_H
#define SERVER_H

#include <unordered_map>
#include <vector>
#include <set>
#include <algorithm>
#include <omp.h>
#include <cmath>
#include "DSSE_Types.h"
#include "CryptoUtils.h"

// --- Oblivious Map Implementation (Path ORAM) ---
class ObliviousDict {
private:
    int height;
    int num_buckets;
    // The Tree: Linearized array of Buckets
    std::vector<OMAP_Bucket> tree;
    // Position Map: Maps PairTag -> LeafID 
    std::unordered_map<PairTag, int> pos_map;
    // Stash
    std::vector<OMAP_Entry> stash;
    
    KeyType k_oram;

    int getRandomLeaf() {
        return rand() % (1 << height);
    }

    int getBucketIdx(int leaf, int level) {
        return (1 << level) - 1 + (leaf >> (height - level));
    }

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

        // Read Path
        for (int l = 0; l <= height; ++l) {
            int idx = getBucketIdx(leaf_pos, l);
            OMAP_Bucket& bucket = tree[idx];
            // Simulate Decryption Cost (AES)
            CryptoUtils::PRF(k_oram, &idx, sizeof(idx));

            for (int z = 0; z < OMAP_Z; ++z) {
                if (!bucket.slots[z].isEmpty) {
                    stash.push_back(bucket.slots[z]);
                    bucket.slots[z].isEmpty = true; 
                }
            }
        }

        // Process Stash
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

        // Write Path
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
                } else {
                    i++;
                }
            }
            while (count < OMAP_Z) {
                bucket.slots[count++].isEmpty = true;
            }
            // Simulate Encryption Cost
            CryptoUtils::PRF(k_oram, &idx, sizeof(idx)); 
        }

        return old_val;
    }

    size_t getStorageBytes() {
        return tree.size() * sizeof(OMAP_Bucket) + pos_map.size() * (sizeof(PairTag) + sizeof(int));
    }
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
        for(auto& kv : Store) {
            size += sizeof(LabelType) + kv.second.C_val.size() + sizeof(Block);
        }
        return size;
    }

    int checkPairTag(const PairTag& tag) {
        return Dict.access(tag, 0, false); 
    }

    void setPairTag(const PairTag& tag, int n_leaf) {
        Dict.access(tag, n_leaf, true);
    }

    void removePairTag(const PairTag& tag) {
        Dict.access(tag, 0, false, true);
    }

    void applyUpdateList(const std::vector<UpdatePayload>& U) {
        for (const auto& item : U) {
            Store[item.L] = item.Rec;
        }
    }

    // 【修改】返回 vector<vector<unsigned char>> 以支持 32B ID Blob
    std::vector<std::vector<unsigned char>> search(
        const Block& tk,
        const KeyType& K_old,
        const KeyType& Delta,
        int sr, int c_sr, int M, int N_cap, int N_w,
        const std::set<Block>& QTokens
    ) {
        std::vector<std::vector<unsigned char>> FinalResults;
        std::vector<std::pair<int, int>> Q;
        std::set<LabelType> V; 

        if (sr != 0) Q.push_back({sr, c_sr});

        while (!Q.empty()) {
            auto [n, c] = Q.back();
            Q.pop_back();

            Block L_target = CryptoUtils::H_addr(tk, n, c) ^ K_old;
            bool found = false;
            
            if (Store.count(L_target)) found = true;
            else {
                Block L_updated = L_target ^ Delta;
                if (Store.count(L_updated)) {
                    L_target = L_updated;
                    found = true;
                }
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

                    #pragma omp for schedule(dynamic)
                    for (int k = start_k; k > end_k_exclusive; --k) {
                        int curr_k = k; 
                        while (curr_k >= ll) {
                            int array_idx = N_cap + curr_k - 1;
                            Block L_leaf = CryptoUtils::H_addr(tk, array_idx, 1) ^ K_old; 
                            bool leaf_found = false;

                            if (Store.count(L_leaf)) leaf_found = true;
                            else {
                                Block L_leaf_up = L_leaf ^ Delta;
                                if (Store.count(L_leaf_up)) {
                                    L_leaf = L_leaf_up;
                                    leaf_found = true;
                                }
                            }

                            if (!leaf_found) break; 

                            EncryptedRecord rec = Store[L_leaf];
                            local_V.push_back(L_leaf);

                            std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, array_idx, 1, rec.C_val.size());
                            std::vector<unsigned char> Payload = rec.C_val;
                            for(size_t i=0; i<Payload.size(); ++i) Payload[i] ^= Mask[i];

                            // 【修改】解析 32B ID
                            if (Payload.size() >= 32) {
                                std::vector<unsigned char> c_data_blob(32);
                                std::memcpy(c_data_blob.data(), Payload.data(), 32);
                                
                                bool isMatch = true;
                                size_t tag_start = 32;
                                while(tag_start < Payload.size()) {
                                    Block tag;
                                    std::memcpy(tag.data, Payload.data() + tag_start, 32);
                                    if (QTokens.find(tag) == QTokens.end()) {
                                        isMatch = false; break;
                                    }
                                    tag_start += 32;
                                }
                                if (isMatch) local_results.push_back(c_data_blob);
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
                EncryptedRecord rec = Store[L_target];
                V.insert(L_target);

                std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, n, c, rec.C_val.size());
                std::vector<unsigned char> Payload = rec.C_val;
                for(size_t i=0; i<Payload.size(); ++i) Payload[i] ^= Mask[i];

                if (n >= N_cap) { 
                     // Leaf Node
                     if (Payload.size() >= 32) {
                         std::vector<unsigned char> c_data_blob(32);
                         std::memcpy(c_data_blob.data(), Payload.data(), 32);

                         bool isMatch = true;
                         size_t tag_start = 32;
                         while(tag_start < Payload.size()) {
                             Block tag;
                             std::memcpy(tag.data, Payload.data() + tag_start, 32);
                             if (QTokens.find(tag) == QTokens.end()) {
                                 isMatch = false; break;
                             }
                             tag_start += 32;
                         }
                         if (isMatch) FinalResults.push_back(c_data_blob);
                     }
                } else { 
                    // Internal Node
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
                    if (nodeHandler.mapped().hasD) {
                        nodeHandler.mapped().D = nodeHandler.mapped().D ^ Delta;
                    }
                    Store.insert(std::move(nodeHandler));
                }
            }
        }
        return FinalResults;
    }
};

#endif