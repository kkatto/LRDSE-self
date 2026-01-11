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

// 保持 ObliviousDict 不变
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
    Server(int max_n = 524288) : Dict(max_n) {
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

    // [Search 重构] 严格遵循 RO(SE)^2 逻辑：Tree Hit 优先，Scan Miss 兜底
    std::vector<std::vector<unsigned char>> search(
        const Block& tk, const KeyType& K_old, const KeyType& Delta,
        int sr, int c_sr, int M, int N_cap, int N_w,
        const std::set<Block>& QTokens
    ) {
        std::vector<std::vector<unsigned char>> FinalResults;
        std::vector<std::pair<int, int>> Q;
        std::set<LabelType> V;

        FinalResults.reserve(100); 

        if (sr != 0) Q.push_back({sr, c_sr});

        // 预分配 Buffer 避免重复 Malloc
        std::vector<unsigned char> MaskBuf;

        while (!Q.empty()) {
            auto [n, c] = Q.back(); Q.pop_back();

            // 1. 计算地址 (包含 Re-Update 逻辑)
            Block L_target = CryptoUtils::H_addr(tk, n, c) ^ K_old;
            bool found = false;

            if (Store.count(L_target)) {
                found = true;
                // 只有找到了根节点，才有可能进行剪枝搜索
                // std::cout << "[DEBUG] Tree HIT! Root found. Label: " << std::endl;
            }
            else {
                Block L_updated = L_target ^ Delta;
                if (Store.count(L_updated)) { L_target = L_updated; found = true; }
                // else {
                //     std::cout << "[DEBUG] Tree MISS! Root NOT found. Fallback to FULL SCAN." << std::endl;
                // }
            }

            // =========================================================
            // Case A: 节点存在 (Tree Hit) -> 必须走树结构，严禁回溯!
            // =========================================================
            if (found) {
                const EncryptedRecord& rec = Store[L_target];
                V.insert(L_target);

                // 解密 Payload
                CryptoUtils::H_val_buffered(tk, n, c, MaskBuf, rec.C_val.size());
                for(size_t i=0; i<rec.C_val.size(); ++i) MaskBuf[i] ^= rec.C_val[i];

                if (n >= N_cap) { // 叶子节点 (Leaf Node)
                    // 验证 Token 并添加结果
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
                        }
                    }
                    // 【关键修复】: 在这里绝对不要检查 rec.D 或执行 Chain Jump！
                    // 因为通过树找到的叶子就是当前有效的最新版本。
                } 
                else { // 内部节点 (Internal Node)
                    // 解析左右孩子并加入队列
                    int left, cntL, right, cntR;
                    if (MaskBuf.size() >= 16) {
                        std::memcpy(&left, MaskBuf.data(), 4);
                        std::memcpy(&cntL, MaskBuf.data()+4, 4);
                        std::memcpy(&right, MaskBuf.data()+8, 4);
                        std::memcpy(&cntR, MaskBuf.data()+12, 4);
                        
                        // 只有有效的孩子才加入队列
                        if (right != 0) Q.push_back({right, cntR});
                        if (left != 0) Q.push_back({left, cntL});
                    }
                }
            }
            // =========================================================
            // Case B: 节点不存在 (Empty Node) -> 触发范围扫描 (Scan Mode)
            // =========================================================
            else {
                // 这是一个 lazy insert 造成的空洞，需要扫描它覆盖的叶子范围
                int ll, rl;
                GetLeafRange(n, N_cap, ll, rl);
                if (rl > N_w) rl = N_w;
                if (ll > rl) continue;
                //std::cout << "[DEBUG] Scanning Range: [" << ll << ", " << rl << "]" << std::endl;

                int start_k = rl;
                int end_k_exclusive = std::max(ll, rl - M + 1) - 1;
                int range_size = start_k - end_k_exclusive;

                // 只有在兜底扫描时，才启用 M-way 并行和链式回溯
                #pragma omp parallel if(range_size >= 2000)
                {
                    std::vector<std::vector<unsigned char>> local_results;
                    std::vector<LabelType> local_V;
                    std::vector<unsigned char> ThreadMaskBuf; 

                    #pragma omp for schedule(static) nowait
                    for (int k = start_k; k > end_k_exclusive; --k) {
                        int curr_k = k;
                        while (curr_k >= ll) {
                            int array_idx = N_cap + curr_k - 1;
                            // 注意：在扫描模式下，叶子的 cnt 默认为 1 (Lazy 的特征)
                            // 除非之前有过 Update 导致 cnt 增加，但如果有 Update，
                            // 上面的 Tree Hit 就应该命中了。所以这里假设 cnt=1 是合理的兜底。
                            // 但为了鲁棒性，还是只查 cnt=1。
                            Block L_leaf = CryptoUtils::H_addr(tk, array_idx, 1) ^ K_old;
                            bool leaf_found = false;

                            if (Store.count(L_leaf)) leaf_found = true;
                            else {
                                Block L_leaf_up = L_leaf ^ Delta;
                                if (Store.count(L_leaf_up)) { L_leaf = L_leaf_up; leaf_found = true; }
                            }

                            if (!leaf_found) break; // 如果连 cnt=1 都没有，说明真的没有数据

                            const EncryptedRecord& rec = Store.at(L_leaf);
                            local_V.push_back(L_leaf);

                            CryptoUtils::H_val_buffered(tk, array_idx, 1, ThreadMaskBuf, rec.C_val.size());
                            for(size_t i=0; i<rec.C_val.size(); ++i) ThreadMaskBuf[i] ^= rec.C_val[i];

                            // 验证 Token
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

                            // 【链式回溯 - 仅在此处启用】
                            // 在兜底扫描中，我们允许利用 D 跳过空隙或查找 lazy 链
                            if (!rec.hasD) break;
                            if ((rec.D ^ CryptoUtils::H_chain(tk, array_idx)) == Block()) break;
                            curr_k -= M; // M-way 跳转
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
        
        // Write back logic (Re-Update)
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