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
            // --- DELETION LOGIC (FIXED) ---
            int n_target_idx = getLeafIndex(n_target);
            int p = getStaticParent(n_target_idx);

            int s; 
            bool p_exists = (Topo[w].find(p) != Topo[w].end());

            if (p_exists) {
                Node pNode = Topo[w][p];
                int effective_left = (pNode.Left != 0) ? pNode.Left : (p * 2);
                int effective_right = (pNode.Right != 0) ? pNode.Right : (p * 2 + 1);

                if (effective_left == n_target_idx) s = effective_right;
                else s = effective_left;
            } else {
                int left_static = p * 2;
                int right_static = p * 2 + 1;
                s = (n_target_idx == left_static) ? right_static : left_static;
            }

            // Step 4.1: Update Sibling 's' Counter
            Node sNode = Topo[w][s]; 
            sNode.Cnt++;
            Topo[w][s] = sNode;

            EncryptedRecord rec_s;
            LabelType L_s;
            
            // Re-encrypt Sibling
            if (s >= N_cap) { 
                std::vector<unsigned char> Payload(32 + 32, 0); 
                std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, s, sNode.Cnt, Payload.size());
                for(size_t i=0; i<Payload.size(); ++i) Payload[i] ^= Mask[i];
                
                rec_s.C_val = Payload;
                rec_s.D = Block(); 
                rec_s.hasD = true;
            } else { 
                // Internal Node
                // 【关键修复】：正确计算 real_sLeft/Right 并且 **使用了它们**
                int real_sLeft = (sNode.Left != 0) ? sNode.Left : (s * 2);
                int real_sRight = (sNode.Right != 0) ? sNode.Right : (s * 2 + 1);
                
                Node sL = Topo[w][real_sLeft];
                Node sR = Topo[w][real_sRight];
                
                // 将计算出的真实索引写入 Payload，而不是写入可能的 0
                int b[4] = {real_sLeft, sL.Cnt, real_sRight, sR.Cnt};
                
                std::vector<unsigned char> Payload(16);
                std::memcpy(Payload.data(), b, 16);
                
                std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, s, sNode.Cnt, 16);
                for(size_t i=0; i<16; ++i) Payload[i] ^= Mask[i];
                rec_s.C_val = Payload;
                rec_s.hasD = false;
            }
            L_s = CryptoUtils::H_addr(tk, s, sNode.Cnt) ^ st.K_current;
            U.push_back({L_s, rec_s});

            // Step 4.2: Bubble Up
            int gp = getStaticParent(p);
            int curr = gp;
            int child_that_moved = p;
            int new_child_loc = s;

            while (curr >= 1) {
                 Node cNode = Topo[w][curr];
                 cNode.Cnt++;
                 
                 int effective_left = (cNode.Left != 0) ? cNode.Left : (curr * 2);
                 int effective_right = (cNode.Right != 0) ? cNode.Right : (curr * 2 + 1);

                 if (effective_left == child_that_moved) 
                     cNode.Left = new_child_loc;
                 else if (effective_right == child_that_moved)
                     cNode.Right = new_child_loc;
                 
                 Topo[w][curr] = cNode;

                 // 这里也应用相同的逻辑，确保 payload 一致
                 int real_Left = (cNode.Left != 0) ? cNode.Left : (curr * 2);
                 int real_Right = (cNode.Right != 0) ? cNode.Right : (curr * 2 + 1);

                 Node nL = Topo[w][real_Left];
                 Node nR = Topo[w][real_Right];
                 
                 int b[4] = {real_Left, nL.Cnt, real_Right, nR.Cnt};
                 std::vector<unsigned char> Payload(16);
                 std::memcpy(Payload.data(), b, 16);
                 
                 std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, curr, cNode.Cnt, 16);
                 for(size_t i=0; i<16; ++i) Payload[i] ^= Mask[i];

                 EncryptedRecord rec;
                 rec.C_val = Payload;
                 rec.hasD = false;
                 
                 LabelType L = CryptoUtils::H_addr(tk, curr, cNode.Cnt) ^ st.K_current;
                 U.push_back({L, rec});

                 child_that_moved = curr;
                 new_child_loc = curr;
                 curr = getStaticParent(curr);
            }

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

        int sr = 1; 
        Node srNode = Topo[w1][sr];
        int c_sr = srNode.Cnt;
        if (c_sr == 0) c_sr = 1; 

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
};

#endif