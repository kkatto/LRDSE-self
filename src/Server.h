#ifndef SERVER_H
#define SERVER_H

#include <unordered_map>
#include <vector>
#include <set>
#include <algorithm>
#include <omp.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include "DSSE_Types.h"
#include "CryptoUtils.h"
#include "KUPRF.h"
#include "common.h"

// ObliviousDict 保持不变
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
    
    KUPRF kuprf;

    // 【新增】用于 Server 端的合法模拟数据
    unsigned char mock_key[32]; // 用来生成点
    unsigned char mock_valid_point[33]; // 合法的 Point
    unsigned char mock_valid_token[32]; // 合法的 Token/Delta

    int N_cap;

    // 获取层级信息 (同 Client)
    void getLayerInfo(int n, int N_cap, int& offset, int& size) {
        offset = 0;
        size = N_cap;
        while (size > 0) {
            if (n <= offset + size) return;
            offset += size;
            size /= 2;
        }
    }

    // 计算内部节点覆盖的叶子范围 [ll, rl]
    void GetLeafRange(int n, int N_cap, int& ll, int& rl) {
        if (n <= N_cap) { // It's a leaf
            ll = n; rl = n; return;
        }
        int offset, size;
        getLayerInfo(n, N_cap, offset, size);
        int idx = n - offset - 1;
        
        // 覆盖的叶子数 ratio = N_cap / size
        int coverage = N_cap / size;
        ll = idx * coverage + 1;
        rl = (idx + 1) * coverage;
    }
    
    int get_h(int n){
        int h;
        h = ceil(1+log(N_cap)/log(2)-log(2*N_cap-n)/log(2));
        return h;
    }

public:
    Server(int max_n = 524288) : Dict(max_n) {
        Store.reserve(max_n * 2); 

        // [Added] 初始化
        static bool is_kuprf_init = false;
        if(!is_kuprf_init) {
            KUPRF::init(); 
            is_kuprf_init = true;
        }
        // 【新增】初始化合法数据
        kuprf.key_gen(mock_key);
        std::string _dummy = "server_mock";
        kuprf.Eval(mock_valid_point, mock_key, _dummy, 0, op_add);
        kuprf.key_gen(mock_valid_token);
    }
    size_t getServerStorageBytes() {
        size_t size = Dict.getStorageBytes();
        for(auto& kv : Store) size += sizeof(LabelType) + kv.second.C_val.size() + sizeof(Block);
        return size;
    }
    int checkPairTag(const PairTag& tag) { return Dict.access(tag, 0, false); }
    void setPairTag(const PairTag& tag, int n_leaf) { Dict.access(tag, n_leaf, true); }
    void removePairTag(const PairTag& tag) { Dict.access(tag, 0, false, true); }
    void applyUpdateList(const std::vector<UpdatePayload>& U) { 
        for (const auto& item : U) Store[item.L] = item.Rec; 
        // 打印Store中的所有键值对
        //std::cout << "插入，服务器存储Size: " << Store.size() << std::endl;
    }

    std::vector<std::vector<unsigned char>> search(
        const Block& tk, const KeyType& K_old, const KeyType& Delta,
        int sn, int cnt_i, int cnt_d, int M, int N_cap,
        const std::set<Block>& QTokens
    ) {
        N_cap = N_cap;
        std::vector<std::vector<unsigned char>> FinalResults;
        std::vector<std::pair<int, int>> Q;
        std::set<LabelType> V; 
        FinalResults.reserve(100);

        // [Added]
        unsigned char mock_out[33];

        if (sn != 0) Q.push_back({sn, cnt_d});
        std::vector<unsigned char> MaskBuf;

        while (!Q.empty()) {
            auto [n, c] = Q.back(); Q.pop_back();

            Block L_target = CryptoUtils::H_addr(tk, n, c) ^ K_old;
            bool found = false;
            
            if (Store.count(L_target)) found = true;

            // Case A: Tree Hit
            if (found) {
                const EncryptedRecord& rec = Store[L_target];
                V.insert(L_target); // Re-Update
                CryptoUtils::H_val_buffered(tk, n, c, MaskBuf, rec.C_val.size());
                for(size_t i=0; i<rec.C_val.size(); ++i) MaskBuf[i] ^= rec.C_val[i];

                if (n <= N_cap) { // Leaf (1..N)
                    // Token Check ...
                    if (MaskBuf.size() >= 32) {
                        bool allTokensFound = true;
                        if (!QTokens.empty()) {
                            for (const auto& qToken : QTokens) {
                                bool tokenFound = false;
                                size_t tag_start = 32;
                                while(tag_start < MaskBuf.size()) {
                                    if (std::memcmp(MaskBuf.data() + tag_start, qToken.data, 32) == 0) {
                                        tokenFound = true; break;
                                    }
                                    tag_start += 32;
                                }
                                if (!tokenFound) { allTokensFound = false; break; }
                            }
                        }
                        if (allTokensFound) {
                            std::vector<unsigned char> blob(32);
                            std::memcpy(blob.data(), MaskBuf.data(), 32);
                            FinalResults.push_back(blob); 
                            //std::cout << "直接找到叶子节点" << n << "," << c << std::endl;
                        }
                    }
                } else { // Internal
                    int left, cntL, right, cntR;
                    if (MaskBuf.size() >= 16) {
                        std::memcpy(&left, MaskBuf.data(), 4);
                        std::memcpy(&cntL, MaskBuf.data()+4, 4);
                        std::memcpy(&right, MaskBuf.data()+8, 4);
                        std::memcpy(&cntR, MaskBuf.data()+12, 4);
                        
                        // Pruning logic: If pointer is valid (non-zero), push to queue.
                        // Pruned paths will point to Sibling (which is valid), or 0 (if deleted).
                        // if (right > 0) Q.push_back({right, cntR});
                        // if (left > 0) Q.push_back({left, cntL});
                        Q.push_back({left, cntL});
                        int rightNode_h = get_h(right);
                        int rNode_lln = 2 * N_cap + pow(2,rightNode_h-1)*(right-1) - pow(2,rightNode_h)*N_cap + 1;
                        if(rNode_lln <= cnt_i){
                            Q.push_back({right,cntR});
                        }
                        //std::cout << "当前节点是：" << n << "找到内部节点" << left << "," << cntL << "," << right << "," << cntR << std::endl;
                    }
                }
            }
            // Case B: Tree Miss (Lazy Range Scan)
            else {
                //std::cout << "没找到" << n << "," <<c << std::endl;
                //int h = get_h(n);
                //std::cout << "没找到，h是" << h << std::endl;
                int ll, rl;
                GetLeafRange(n, N_cap, ll, rl);
                if (rl > cnt_i) rl = cnt_i; 
                if (ll > rl) continue;
                // ll = 2*N_cap + pow(2,h-1)*(n-1) - pow(2,h)*N_cap + 1;
                // rl = ll + pow(2,h-1) - 1;
                // if(cnt_i < rl) {
                //     rl = cnt_i;
                // }
                // std::cout << "没找到，N_cap是" << N_cap << std::endl;
                // std::cout << "没找到，ll算出来是" << ll << std::endl;
                // std::cout << "没找到，rl算出来是" << rl << std::endl;
                // std::cout << "没找到，cnt_i是" << cnt_i << std::endl;

                int start_scan_k = rl;
                int end_scan_k = std::max(ll, rl - M + 1);
                int total_items = rl - ll + 1;
                //std::cout << "当前节点：" << n <<"，没找到，start_scan_k：" << start_scan_k << "," << ll << std::endl;

                // M-way Scan Logic
                #pragma omp parallel if(total_items >= 3000)
                {
                    std::vector<std::vector<unsigned char>> local_results;
                    std::vector<LabelType> local_V;
                    std::vector<unsigned char> ThreadMaskBuf; 

                    #pragma omp for schedule(dynamic) nowait
                    for (int k = start_scan_k; k >= end_scan_k; --k) {
                         int curr_k = k;
                         // 注意：这里叶子 ID 直接就是 k (1..N)
                         Block L_curr = CryptoUtils::H_addr(tk, curr_k, 1) ^ K_old;
                         
                         while (curr_k >= ll) {
                             bool chain_found = false;
                             if (Store.count(L_curr)) chain_found = true;
                            //  else {
                            //      Block L_up = L_curr ^ Delta;
                            //      if (Store.count(L_up)) { L_curr = L_up; chain_found = true; }
                            //  }
                             
                             if (!chain_found) {
                                
                                break;
                            } 
                             
                             const EncryptedRecord& rec = Store.at(L_curr);
                             local_V.push_back(L_curr); 
                             
                             // 叶子 ID 就是 curr_k
                             CryptoUtils::H_val_buffered(tk, curr_k, 1, ThreadMaskBuf, rec.C_val.size());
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
                                     //std::cout << "M路找到叶子节点" << curr_k << std::endl;
                                 }
                             }
                             
                             if (rec.hasD) {
                                 L_curr = rec.D ^ CryptoUtils::H_chain(tk, curr_k);
                                 curr_k -= M;
                             } else {
                                 break;
                             }
                         }
                    }
                    #pragma omp critical
                    {
                        FinalResults.insert(FinalResults.end(), local_results.begin(), local_results.end());
                        for(auto l : local_V) V.insert(l);
                    }
                }
            }
        }
        
        // Re-Update Logic
        for (const auto& L : V) {
            Block L_new = L ^ Delta;
            if (L != L_new) {
                // [Added] 模拟 Re-Update 写入的开销
                // 对应 nodeHandler.key() = L_new 和 D = D ^ Delta
                // 实际发生两次 update 计算 (一次Key，一次Value中的指针)
                kuprf.update(mock_out, mock_valid_token, mock_valid_point);
                //kuprf.update(mock_out, mock_valid_token, mock_valid_point);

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