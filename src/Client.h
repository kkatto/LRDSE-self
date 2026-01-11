#ifndef CLIENT_H
#define CLIENT_H

#include "DSSE_Types.h"
#include "Server.h"
#include "CryptoUtils.h"
#include <unordered_map>
#include <algorithm>
#include <vector>
#include <iostream>

class Client {
private:
    int N_cap;
    int M;
    KeyType K_f, K_s, k_x, k_i; 
    KeyType K_safe; 
    
    // Topo: w -> (node_index -> NodeObj)
    std::unordered_map<KeywordType, std::unordered_map<int, Node>> Topo;
    // State: w -> ClientState
    std::unordered_map<KeywordType, ClientState> State;

    int getStaticParent(int n) {
        return n >> 1;
    }
    
    int getLeafIndex(int n_leaf) {
        return N_cap + n_leaf - 1;
    }

public:
    Client(int capacity, int parallel_M = 4) : N_cap(capacity), M(parallel_M) {}
    
    void setup(Server& server) {
        K_f = CryptoUtils::genKey();
        K_s = CryptoUtils::genKey();
        k_x = CryptoUtils::genKey();
        k_i = CryptoUtils::genKey();
        
        KeyType K_loc_init = CryptoUtils::genKey();
        K_safe = K_s ^ K_loc_init;
    }

    void update(Server& server, bool isIns, KeywordType w, IDType id, const std::vector<KeywordType>& W_doc = {}) {
        // 1. Generate ephemeral Loc key (Simulated)
        KeyType K_loc_now = CryptoUtils::genKey(); 

        // 2. PairTag generation
        std::vector<unsigned char> buf;
        buf.resize(sizeof(w) + sizeof(id));
        std::memcpy(buf.data(), &w, sizeof(w));
        std::memcpy(buf.data()+sizeof(w), &id, sizeof(id));
        PairTag tag = CryptoUtils::F_alg(k_i, buf);

        // Check strict existence
        int existing_leaf = server.checkPairTag(tag);
        if (isIns && existing_leaf != -1) return; // Already exists
        if (!isIns && existing_leaf == -1) return; // Not exists
        int n_target = (!isIns) ? existing_leaf : 0; 

        // 3. Load State
        if (State.find(w) == State.end()) {
            ClientState s;
            s.K_current = K_loc_now; 
            s.N_w = 0;
            s.LastLocs.resize(M, Block());
            State[w] = s;
        }
        ClientState& st = State[w];
        Block tk = CryptoUtils::F_gen(K_f, w);
        std::vector<UpdatePayload> U;

        if (isIns) {
            // --- INSERTION LOGIC (unchanged) ---
            st.N_w++;
            int n_leaf_cnt = st.N_w;
            if (st.N_w > N_cap) { std::cerr << "Err: Overflow" << std::endl; return; }
            int n_leaf_idx = getLeafIndex(n_leaf_cnt);

            int track_id = n_leaf_cnt % M;
            LabelType L_prev = st.LastLocs[track_id];
            Block D = CryptoUtils::H_chain(tk, n_leaf_idx) ^ L_prev;

            Node leafNode; leafNode.Cnt = 1;
            Topo[w][n_leaf_idx] = leafNode;

            std::vector<unsigned char> Payload;
            std::vector<unsigned char> encIDBlob = CryptoUtils::EncAES(K_safe, id);
            Payload = encIDBlob; 

            for (auto w_prime : W_doc) {
                if (w_prime == w) continue;
                std::vector<unsigned char> pbuf(sizeof(w) + sizeof(w_prime));
                std::memcpy(pbuf.data(), &w, sizeof(w));
                std::memcpy(pbuf.data()+sizeof(w), &w_prime, sizeof(w_prime));
                Block t = CryptoUtils::F_alg(k_x, pbuf);
                size_t old_sz = Payload.size();
                Payload.resize(old_sz + 32);
                std::memcpy(Payload.data() + old_sz, t.data, 32);
            }

            std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, n_leaf_idx, 1, Payload.size());
            for(size_t i=0; i<Payload.size(); ++i) Payload[i] ^= Mask[i];

            EncryptedRecord rec;
            rec.C_val = Payload;
            rec.D = D;
            rec.hasD = true;

            LabelType L_leaf = CryptoUtils::H_addr(tk, n_leaf_idx, 1) ^ st.K_current;
            U.push_back({L_leaf, rec});

            st.LastLocs[track_id] = L_leaf;
            server.setPairTag(tag, n_leaf_cnt); 
            
        } else { 
            // --- DELETION LOGIC (FIXED: Strictly DistSSE / RO(SE)^2 Logic) ---
            
            // 1. 计算目标叶子节点及其父节点的位置
            int n_target_idx = getLeafIndex(n_target);
            int p = getStaticParent(n_target_idx);

            // 2. 确定 Sibling (s) 的位置
            // 由于是 Lazy Insertion，p 可能从未在 Topo 中出现过（即 p 是静态的）。
            // 我们必须通过静态计算或者查找 Topo 来确定 s 的位置。
            int s; 
            bool p_exists = (Topo[w].find(p) != Topo[w].end());

            if (p_exists) {
                Node pNode = Topo[w][p];
                int effective_left = (pNode.Left != 0) ? pNode.Left : (p * 2);
                // 如果左孩子是目标，则右孩子是兄弟；反之亦然
                if (effective_left == n_target_idx) 
                    s = (pNode.Right != 0) ? pNode.Right : (p * 2 + 1);
                else 
                    s = effective_left;
            } else {
                // p 不在 Topo 中，说明它是初始状态，直接用静态计算
                int left_static = p * 2;
                int right_static = p * 2 + 1;
                s = (n_target_idx == left_static) ? right_static : left_static;
            }

            // 【关键点 1】：绝对不要修改 s (Sibling)！也不要生成它的 rec。
            // 我们只需要获取 s 当前的状态（ID 和 Cnt），以便写入到 gp 中。
            
            // 获取 s 当前的计数器。
            // 如果 s 在 Topo 中（说明它之前被更新过或作为 Root 存在过），用 Topo 中的 Cnt。
            // 如果 s 不在 Topo 中（说明它是一个惰性插入的叶子，或者从未被触碰的静态节点），默认为 1。
            int s_current_cnt = 1; 
            if (Topo[w].count(s)) {
                s_current_cnt = Topo[w][s].Cnt;
            }

            // Step 4.2: Bubble Up (向上冒泡，更新祖先)
            // 从 p 的父节点 (gp) 开始更新。
            // 逻辑是：gp 原本指向 p，现在我们要让它直接指向 s。
            int gp = getStaticParent(p);
            int curr = gp;
            
            // 记录“被移除/跳过”的孩子位置和“新接入”的孩子信息
            int child_that_moved = p; 
            int new_child_loc = s;    
            int new_child_cnt = s_current_cnt; 

            // 只要 curr 还是有效的树节点（Root 是 1），就继续向上
            while (curr >= 1) {
                 // 获取当前节点（祖先）的状态
                 // 如果 curr 不在 Topo 中（Lazy），创建一个新的（Cnt 默认为 0）
                 Node cNode;
                 if (Topo[w].count(curr)) {
                     cNode = Topo[w][curr];
                 }
                 // 【关键点 2】：祖先节点的内容变了（指针变了），版本号必须增加
                 // 如果是新创建的节点，Cnt 变为 1；如果是旧节点，Cnt 递增
                 cNode.Cnt++; 
                 
                 // 确定当前节点原本指向的左右孩子（用于判断哪个孩子被替换了）
                 int effective_left = (cNode.Left != 0) ? cNode.Left : (curr * 2);
                 int effective_right = (cNode.Right != 0) ? cNode.Right : (curr * 2 + 1);

                 // 更新指针：如果左孩子是“被移除的那条路”，更新为“新接入的那条路”
                 // 注意：我们只在 Topo 中记录 Node ID，不记录 Count（Count 在 Payload 里）
                 if (effective_left == child_that_moved) {
                     cNode.Left = new_child_loc;
                 } else if (effective_right == child_that_moved) {
                     cNode.Right = new_child_loc;
                 }
                 
                 // 保存更新后的节点状态到 Topo
                 Topo[w][curr] = cNode;

                 // --- 生成 Payload (发送给 Server) ---
                 // Payload 包含 {Left, CntL, Right, CntR}
                 int real_Left = (cNode.Left != 0) ? cNode.Left : (curr * 2);
                 int real_Right = (cNode.Right != 0) ? cNode.Right : (curr * 2 + 1);

                 // 获取左右孩子的 Counter，写入 Payload
                 int cntL = 1;
                 int cntR = 1;

                 // 左孩子 Counter
                 if (real_Left == new_child_loc) {
                     cntL = new_child_cnt; // 这是我们刚才连上来的节点 (s 或 下一层冒上来的)
                 } else if (Topo[w].count(real_Left)) {
                     cntL = Topo[w][real_Left].Cnt; // 其他已经存在的节点
                 }
                 // (如果不在 Topo 中且不是 new_child，默认为 1，即静态叶子)

                 // 右孩子 Counter
                 if (real_Right == new_child_loc) {
                     cntR = new_child_cnt;
                 } else if (Topo[w].count(real_Right)) {
                     cntR = Topo[w][real_Right].Cnt; // 其他已经存在的节点
                 }

                 // 序列化 Payload (4个 int)
                 int b[4] = {real_Left, cntL, real_Right, cntR};
                 std::vector<unsigned char> Payload(16);
                 std::memcpy(Payload.data(), b, 16);
                 
                 // 加密 Payload (XOR Mask)
                 std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, curr, cNode.Cnt, 16);
                 for(size_t i=0; i<16; ++i) Payload[i] ^= Mask[i];

                 EncryptedRecord rec;
                 rec.C_val = Payload;
                 rec.hasD = false; // 内部节点不需要 D
                 
                 // 计算 Label 并添加到更新列表
                 LabelType L = CryptoUtils::H_addr(tk, curr, cNode.Cnt) ^ st.K_current;
                 U.push_back({L, rec});

                 // 准备下一轮循环：当前节点 curr 变成了“新接入的孩子”，向上传递
                 child_that_moved = curr;
                 new_child_loc = curr;
                 new_child_cnt = cNode.Cnt; // 父节点指向 curr 时，需要使用 curr 的新 Cnt
                 curr = getStaticParent(curr);
            }
            
            // 移除已删除叶子的 tag 映射
            server.removePairTag(tag);
        }
        server.applyUpdateList(U);
    }

    std::vector<IDType> conjunctiveSearch(Server& server, std::vector<KeywordType> keywords) {
        KeyType K_loc_now = CryptoUtils::genKey();
        
        std::sort(keywords.begin(), keywords.end(), [&](KeywordType a, KeywordType b) {
            return State[a].N_w < State[b].N_w;
        });

        KeywordType w1 = keywords[0];
        if (State.find(w1) == State.end() || State[w1].N_w == 0) return {};

        ClientState& st = State[w1];
        KeyType K_old = st.K_current;
        KeyType Delta = K_loc_now ^ K_old;
        st.K_current = K_loc_now; 

        int sr = getSubtreeRoot(st.N_w);
        // 获取 c_sr (即协议中的 d_w)
        int c_sr = 1; 
        if (Topo[w1].count(sr)) {
            c_sr = Topo[w1][sr].Cnt;
        } else {
            // Lazy 状态或未初始化的内部节点，默认版本号为 1
            c_sr = 1;
        }

        // 【关键调试日志】确认 sr 和 dw 是否正确
        // 如果这里计算出的 sr 经常变动，或者 c_sr 没有随着删除增加，那就是问题所在
        // std::cout << "[DEBUG-Search] w=" << w1 
        //           << " Nw=" << st.N_w 
        //           << " -> Calculated sr=" << sr 
        //           << ", d_w(c_sr)=" << c_sr << std::endl;
        // ================= 【核心修正】结束 =================

        for(int j=0; j<M; ++j) {
            st.LastLocs[j] = st.LastLocs[j] ^ Delta;
        }

        Block tk = CryptoUtils::F_gen(K_f, w1);
        
        std::set<Block> QTokens;
        for (size_t i = 1; i < keywords.size(); ++i) {
            std::vector<unsigned char> pbuf(sizeof(w1) + sizeof(keywords[i]));
            std::memcpy(pbuf.data(), &w1, sizeof(w1));
            std::memcpy(pbuf.data()+sizeof(w1), &keywords[i], sizeof(keywords[i]));
            QTokens.insert(CryptoUtils::F_alg(k_x, pbuf));
        }

        std::vector<std::vector<unsigned char>> encResults = server.search(tk, K_old, Delta, sr, c_sr, M, N_cap, st.N_w, QTokens);

        std::vector<IDType> finalRes;
        for(const auto& blob : encResults) {
            finalRes.push_back(CryptoUtils::DecAES(K_safe, blob));
        }
        return finalRes;
    }

    int getSubtreeRoot(int current_Nw) {
        if (current_Nw <= 0) return 1; // 如果没有数据，默认从根开始（或者直接返回空）

        // 你的方案中：叶子节点逻辑范围是 1 到 Nw
        // 映射到物理数组索引：
        // Leaf 1  -> N_cap + 1 - 1 = N_cap
        // Leaf Nw -> N_cap + Nw - 1
        int left_leaf_idx = N_cap; 
        int right_leaf_idx = N_cap + current_Nw - 1;

        // 计算 LCA (最近公共祖先)
        // 因为是完全二叉树（数组实现），且叶子都在同一层
        // 我们只需要将两个索引同时右移，直到它们相等
        int u = left_leaf_idx;
        int v = right_leaf_idx;

        while (u != v) {
            u >>= 1;
            v >>= 1;
        }
        return u; // u 就是 sr
    }
};

#endif