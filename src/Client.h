#ifndef CLIENT_H
#define CLIENT_H

#include "DSSE_Types.h"
#include "Server.h"
#include "CryptoUtils.h"
#include <unordered_map>
#include <algorithm>
#include <vector>
#include <iostream>
#include <cmath>

using namespace std;

class Client {
private:
    int N_cap; // 多少个叶子节点
    int M;
    KeyType K_f, K_s, k_x, k_i; 
    KeyType K_safe; 
    
    // Topo: w -> (node_index -> NodeObj)
    std::unordered_map<KeywordType, std::unordered_map<int, Node>> Topo;
    std::unordered_map<KeywordType, ClientState> State;

    // === 核心修正：基于层级的树坐标计算 (RO(SE)^2 Style) ===
    void getLayerInfo(int n, int& offset, int& size) {
        offset = 0;
        size = N_cap;
        while (size > 0) {
            if (n <= offset + size) return; // Found the layer
            offset += size;
            size /= 2;
        }
    }

    int getParent(int n) {
        if (n == 2 * N_cap - 1) return -1; // Root has no parent
        int offset, size;
        getLayerInfo(n, offset, size);
        int idx = n - offset - 1;
        int parent_offset = offset + size;
        return parent_offset + (idx / 2) + 1;
    }

    int getSibling(int n) {
        if (n == 2 * N_cap - 1) return -1;
        int offset, size;
        getLayerInfo(n, offset, size);
        int idx = n - offset - 1;
        if (idx % 2 == 0) return n + 1;
        else return n - 1;
    }

    bool isLeftChild(int n) {
        if (n == 2 * N_cap - 1) return false;
        int offset, size;
        getLayerInfo(n, offset, size);
        int idx = n - offset - 1;
        return (idx % 2 == 0);
    }

    int getStaticLeftChild(int n) {
        if (n <= N_cap) return -1; 
        int p_offset, p_size;
        getLayerInfo(n, p_offset, p_size);
        int p_idx = n - p_offset - 1;
        int current_layer_size = p_size; 
        int child_layer_size = current_layer_size * 2; 
        int child_layer_offset = p_offset - child_layer_size;
        return child_layer_offset + (p_idx * 2) + 1;
    }

    int getStaticRightChild(int n) {
        return getStaticLeftChild(n) + 1;
    }

    int getRoot(int cnt_i) {
        int Sn = 0;
        int j = ceil(log2(cnt_i));
        Sn = ceil(cnt_i * 1.0 / pow(2,j)) + N_cap / pow(2,j-1) * (pow(2,j)-1);
        return Sn;
    }

    //计算根节点
    int getSn(int cnt_i){
        int Sn = 0;
        int j = ceil(log2(cnt_i));
        Sn = ceil(cnt_i * 1.0 / pow(2,j)) + N_cap / pow(2,j-1) * (pow(2,j)-1);
        return Sn;
    }

    std::vector<int> get_internal_nodes(int cnt_i){
        std::vector<int> res;
        for(size_t j=log2(N_cap);j>=1;j--){
            res.push_back(ceil(cnt_i * 1.0 / pow(2,j)) + N_cap / pow(2,j-1) * (pow(2,j)-1));
        }
        return res;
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
        KeyType K_loc_now = CryptoUtils::genKey(); 
        std::vector<unsigned char> buf(sizeof(w) + sizeof(id));
        std::memcpy(buf.data(), &w, sizeof(w));
        std::memcpy(buf.data()+sizeof(w), &id, sizeof(id));
        PairTag tag = CryptoUtils::F_alg(k_i, buf);

        int existing_leaf = server.checkPairTag(tag);
        if (isIns && existing_leaf != -1) return; 
        if (!isIns && existing_leaf == -1) return; 
        
        if (State.find(w) == State.end()) {
            ClientState s; s.K_current = K_loc_now; s.cnt_i = 0; s.cnt_d = 0; s.sn = 0;
            s.LastLocs.resize(M, Block());
            State[w] = s;
        }
        ClientState& st = State[w];
        Block tk = CryptoUtils::F_gen(K_f, w);
        std::vector<UpdatePayload> U;

        if (isIns) {
            // === INSERTION ===
            st.cnt_i++;
            int n_leaf_cnt = st.cnt_i;
            if (st.cnt_i > N_cap) { std::cerr << "Err: Overflow" << std::endl; return; }
            int n_leaf_idx = n_leaf_cnt;

            // 获取该子树的根节点
            st.sn = getSn(st.cnt_i);

            int track_id = n_leaf_cnt % M;
            LabelType L_prev = st.LastLocs[track_id];
            Block D = CryptoUtils::H_chain(tk, n_leaf_idx) ^ L_prev;

            // 叶子节点不需要存储节点信息
            // Node leafNode; leafNode.Cnt = 1;
            // Topo[w][n_leaf_idx] = leafNode;

            std::vector<unsigned char> Payload = CryptoUtils::EncAES(K_safe, id);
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
            rec.C_val = Payload; rec.D = D; rec.hasD = true;

            LabelType L_leaf = CryptoUtils::H_addr(tk, n_leaf_idx, 1) ^ st.K_current;
            U.push_back({L_leaf, rec});

            st.LastLocs[track_id] = L_leaf;
            server.setPairTag(tag, n_leaf_idx); 

        } else { 
            //std::cout << "删除，客户端要开始删除了，删除的节点是" << existing_leaf << std::endl;
            st.cnt_d++;
            std::vector<int> NN = get_internal_nodes(existing_leaf);

            // for (size_t i = 0; i < NN.size(); i++)
            // {
            //     /* code */
            //     std::cout << "删除，客户端找到了内部节点" << NN[i] << std::endl;
            // }
            
            // vector<Node> batchFind;
            // batchFind.reserve(NN.size());
            // for (size_t  i = 0; i < NN.size(); i++){
            //     /* code */
            //     if (Topo[w].find(NN[i]) != Topo[w].end()) {
            //         batchFind[i] = Topo[w][NN[i]];
            //     } else {
            //         batchFind[i] = Node(); // 如果没有找到键，则赋值一个默认的 Node
            //     }
            // }
            vector<Node> Ins;
            Ins.reserve(NN.size());
            for(size_t i = 0; i < NN.size(); i++) {
                Node In;
                int curr_id = NN[i];

                if (Topo[w].count(curr_id) == 0) {
                    // === Lazy 初始化逻辑 (核心复刻) ===
                    // 对应 Rose-2: if(batchFindReply.value(i) == "")
                    In.Node = curr_id;
                    In.Cnt = 0; // 新节点版本为0
                    In.LeftNum = 0;
                    In.RightNum = 0;

                    // 计算左右孩子节点 ID (完全照搬 Rose-2 的奇偶判断逻辑)
                    if (i == NN.size() - 1) {
                        // 最后一个节点，其孩子是叶子节点
                        // 对应: In.lNode = cnt_i % 2 == 0 ? cnt_i - 1 : cnt_i;
                        In.Left = (existing_leaf % 2 == 0) ? existing_leaf - 1 : existing_leaf;
                        In.Right = (existing_leaf % 2 == 0) ? existing_leaf : existing_leaf + 1;
                        //std::cout << "9的左节点是" << In.Left << "，右节点是" << In.Right << std::endl;
                    } else {
                        // 中间节点，孩子是路径上的下一个节点 NN[i+1] 及其兄弟
                        // 对应: In.lNode = NN[i+1] % 2 == 0 ? NN[i+1] - 1 : NN[i+1];
                        int next_in_path = NN[i+1];
                        In.Left = (next_in_path % 2 == 0) ? next_in_path - 1 : next_in_path;
                        In.Right = (next_in_path % 2 == 0) ? next_in_path : next_in_path + 1;
                    }
                } else {
                    // 节点存在，直接读取
                    // 对应: In = StringToIn(batchFindReply.value(i));
                    In = Topo[w][curr_id];
                }
                
                // 对应: if(In.Num != -1) Ins.push_back(In);
                // 注意：在本地逻辑中，如果之前被删除了这里可能读到 Num=-1 的脏数据，Rose逻辑会过滤掉
                // 但根据 Rose删除逻辑，被删除的节点应该不在路径上了。这里我们直接 push
                if(In.Cnt != -1) {
                    Ins.push_back(In);
                }
            }

            // 3. 执行删除逻辑 (指针重定向 & ClientState更新)
            // 对应 Rose-2: if(Ins.size()>=2) { ... }
            if (Ins.size() >= 2) {
                Node* p = &Ins[Ins.size() - 1]; // 被删除节点的父节点 (Parent)
                Node* gp = &Ins[Ins.size() - 2]; // 祖父节点 (Grandparent)
                
                // 寻找兄弟节点 (Sibling) 用来上位
                Node sib; // 临时存储兄弟信息，只需 Node(ID) 和 Cnt(Version)
                
                // 这里的判断逻辑必须基于 leaf_idx (cnt_i)
                // 对应 Rose-2: if(p->lNode == cnt_i)
                if (p->Left == existing_leaf) {
                    // 左孩子被删，兄弟是右孩子
                    sib.Node = p->Right;
                    // 如果兄弟是叶子(<=N)，版本为0；否则继承 rNum
                    // 对应: if(p->rNode <= N) sib.Num = 0; else sib.Num = p->rNum;
                    // 注意：ClientState 中 cnt_i 应该是总叶子数 N
                    if (p->Right <= N_cap) sib.Cnt = 1; 
                    else sib.Cnt = p->RightNum; 
                } else {
                    // 右孩子被删，兄弟是左孩子
                    sib.Node = p->Left;
                    if (p->Left <= N_cap) sib.Cnt = 1;
                    else sib.Cnt = p->LeftNum;
                }

                // 更新 ClientState 中的 sn (Super Node / Root Tracker)
                // 对应: if(gp->Node > sn) sn = gp->Node;
                if (gp->Node > st.sn) {
                    st.sn = gp->Node;
                }
                
                // 显式写回 sn 到 ClientState (虽然是指针操作，但明确一下)
                // st.cnt_d 已经在最上面加过了

                // 修改祖父节点指针 (Grandparent Update)
                // 对应: if(gp->lNode == p->Node) { gp->lNode = sib.Node; gp->lNum = sib.Num; }
                if (gp->Left == p->Node) {
                    gp->Left = sib.Node;
                    gp->LeftNum = sib.Cnt; // 将兄弟的版本号赋给祖父的左版本记录
                } else {
                    gp->Right = sib.Node;
                    gp->RightNum = sib.Cnt; // 将兄弟的版本号赋给祖父的右版本记录
                }

                // 清理指针 (Rose-2 源码行为)
                p = nullptr;
                gp = nullptr;
            }

            // 4. 将被删除的父节点标记为墓碑 (Tombstone)
            // 对应: Ins[Ins.size()-1].Num = -1;
            Ins.back().Cnt = -1;

            // 5. 批量写回与加密 (Batch Update & Write Back)
            // Rose-2 分为两个 Writer，这里我们合并循环写入 Topo
            // 对应 writer Loop 和 writer2 Loop
            
            // 此时 Ins 最后一个元素已经是 -1 了，循环范围要注意
            // Rose-2 的循环是 for(int i=0; i<Ins.size()-1; i++)，最后单独处理最后一个
            
            for (size_t  i = 0; i < Ins.size() - 1; i++) {
                // 路径版本同步逻辑 (Version Propagation)
                // 对应: if(Ins[i].lNode == Ins[i+1].Node) Ins[i].lNum++;
                // 解释：如果当前节点的左孩子也是路径上的下一个节点，说明我们在向左走，更新左版本号
                if (Ins[i].Left == Ins[i+1].Node) {
                    Ins[i].LeftNum++;
                } else if (Ins[i].Right == Ins[i+1].Node) {
                    Ins[i].RightNum++;
                }
                
                // 自身版本号自增
                // 对应: Ins[i].Num++;
                Ins[i].Cnt++;

                // 更新本地 Topo 存储
                // 对应: writer->Write(...) 发送 InsertMessage
                Topo[w][Ins[i].Node] = Ins[i];

                int b[4] = {Ins[i].Left, Ins[i].LeftNum, Ins[i].Right, Ins[i].RightNum};
                std::vector<unsigned char> Payload(16);
                std::memcpy(Payload.data(), b, 16);
                
                std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, Ins[i].Node, Ins[i].Cnt, 16);
                for(size_t i=0; i<16; ++i) Payload[i] ^= Mask[i];

                EncryptedRecord rec;
                rec.C_val = Payload; rec.hasD = false; 
                
                LabelType L = CryptoUtils::H_addr(tk, Ins[i].Node, Ins[i].Cnt) ^ st.K_current;
                U.push_back({L, rec});
                // === 加密逻辑 (对应 writer2->Write(request)) ===
                // 这里生成 UpdatePayload 并推送到 update_list (模拟发送给服务器)
                
                // 1. 生成 PRF 和 Hash
                // PRF_F(buf_PRF, K_f, w); -> 假设你有对应函数
                // string hash = H1(PRF + NodeID + Cnt);
                
                // 2. 生成 Label L (寻址标签)
                // 对应: kuprf.Eval(..., K_u, hash); L = ...
                // LabelType L = CryptoUtils::calcLabel(st.K_current, Ins[i].Node, Ins[i].Cnt); // 伪代码
                
                // 3. 生成密文 Ciphertext C
                // 对应: C = encrypt_Rose_2(...)
                // EncryptedRecord rec;
                // rec.C_val = CryptoUtils::EncryptNode(k, Ins[i].Left, Ins[i].LeftNum, Ins[i].Right, Ins[i].RightNum);
                
                // 4. 生成 D (Dummy/Padding check)
                // rec.D = ...
                
                // UpdatePayload payload = {L, rec};
                // ServerUpdates.push_back(payload); // 假设有个列表存这个
            }

            // 处理最后一个被置为 -1 的节点 (写回墓碑)
            // 对应: writer->Write(gen_insertMessage(..., -1, ...));
            Node& tombstone = Ins.back(); // 此时 Cnt 已经是 -1
            Topo[w][tombstone.Node] = tombstone; // 在 Topo 中将其逻辑删除







            // === DELETION ===
            // int l = existing_leaf; 
            // int p = getParent(l);
            // int s = getSibling(l);
            // int gp = getParent(p);

            // if (gp == -1) {
            //     server.removePairTag(tag);
            //     return;
            // }

            // int curr = gp;
            // int child_being_replaced = p; 
            // int new_child_loc = s;        
            
            // // 获取 S 的当前版本
            // int new_child_cnt = 1;
            // if (Topo[w].count(s)) new_child_cnt = Topo[w][s].Cnt;
            // Topo[w][p].Cnt = 0;

            // while (curr != -1) {
            //      Node cNode;
            //      if (Topo[w].count(curr)) cNode = Topo[w][curr];
            //      cNode.Cnt++; 
                 
            //      // Lazy 节点实例化
            //      if (cNode.Cnt == 1) {
            //          cNode.Left = getStaticLeftChild(curr);
            //          cNode.Right = getStaticRightChild(curr);
            //      }

            //      // 执行剪枝
            //      if (cNode.Left == child_being_replaced) {
            //          cNode.Left = new_child_loc;
            //      } else if (cNode.Right == child_being_replaced) {
            //          cNode.Right = new_child_loc;
            //      }
                 
            //      Topo[w][curr] = cNode;

            //      // 生成 Payload - 【修复处：使用 new_child_cnt 消除警告并优化】
            //      int cntL = 1; int cntR = 1;
                 
            //      // 如果左孩子是新挂载的节点，直接用 new_child_cnt
            //      if (cNode.Left == new_child_loc) cntL = new_child_cnt;
            //      else if (Topo[w].count(cNode.Left)) cntL = Topo[w][cNode.Left].Cnt;

            //      // 如果右孩子是新挂载的节点，直接用 new_child_cnt
            //      if (cNode.Right == new_child_loc) cntR = new_child_cnt;
            //      else if (Topo[w].count(cNode.Right)) cntR = Topo[w][cNode.Right].Cnt;

            //      int b[4] = {cNode.Left, cntL, cNode.Right, cntR};
            //      std::vector<unsigned char> Payload(16);
            //      std::memcpy(Payload.data(), b, 16);
                 
            //      std::vector<unsigned char> Mask = CryptoUtils::H_val(tk, curr, cNode.Cnt, 16);
            //      for(size_t i=0; i<16; ++i) Payload[i] ^= Mask[i];

            //      EncryptedRecord rec;
            //      rec.C_val = Payload; rec.hasD = false; 
                 
            //      LabelType L = CryptoUtils::H_addr(tk, curr, cNode.Cnt) ^ st.K_current;
            //      U.push_back({L, rec});

            //      // 向上冒泡
            //      child_being_replaced = curr;
            //      new_child_loc = curr;
            //      new_child_cnt = cNode.Cnt; // 更新 cnt，供上一层使用
            //      curr = getParent(curr);
            // }
            server.removePairTag(tag);
        }
        server.applyUpdateList(U);
    }

    std::vector<IDType> conjunctiveSearch(Server& server, std::vector<KeywordType> keywords) {
        KeyType K_loc_now = CryptoUtils::genKey();
        std::sort(keywords.begin(), keywords.end(), [&](KeywordType a, KeywordType b) {
            return State[a].cnt_i < State[b].cnt_i;
        });

        KeywordType w1 = keywords[0];
        if (State.find(w1) == State.end() || State[w1].cnt_i == 0) return {};

        ClientState& st = State[w1];
        KeyType K_old = st.K_current;
        KeyType Delta = K_loc_now ^ K_old;
        st.K_current = K_loc_now;

        // 目前树的根节点
        int sn = st.sn;
        int cnt_i = st.cnt_i;
        // 该根节点被访问了多少次，删除多少次就访问多少次
        int cnt_d = st.cnt_d;

        for(int j=0; j<M; ++j) st.LastLocs[j] = st.LastLocs[j] ^ Delta;

        Block tk = CryptoUtils::F_gen(K_f, w1);
        std::set<Block> QTokens;
        for (size_t i = 1; i < keywords.size(); ++i) {
            std::vector<unsigned char> pbuf(sizeof(w1) + sizeof(keywords[i]));
            std::memcpy(pbuf.data(), &w1, sizeof(w1));
            std::memcpy(pbuf.data()+sizeof(w1), &keywords[i], sizeof(keywords[i]));
            QTokens.insert(CryptoUtils::F_alg(k_x, pbuf));
        }

        std::vector<std::vector<unsigned char>> encResults = server.search(tk, K_old, Delta, sn, cnt_i, cnt_d, M, N_cap, QTokens);

        std::vector<IDType> finalRes;
        for(const auto& blob : encResults) {
            finalRes.push_back(CryptoUtils::DecAES(K_safe, blob));
            
            //IDType decrypted_id = CryptoUtils::DecAES(K_safe, blob);
            //std::cout << "解析答案" << decrypted_id << std::endl;
        }
        return finalRes;
    }
};
#endif