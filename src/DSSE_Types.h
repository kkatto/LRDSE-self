#ifndef DSSE_TYPES_H
#define DSSE_TYPES_H

#include <cstdint>
#include <vector>
#include <cstring>
#include <array>
#include <functional>
#include <iostream>

// --- Basic Types ---
struct Block {
    unsigned char data[32];

    Block() { std::memset(data, 0, 32); }
    Block(const Block& other) { std::memcpy(data, other.data, 32); }
    
    Block& operator=(const Block& other) {
        if (this != &other) std::memcpy(data, other.data, 32);
        return *this;
    }

    bool operator==(const Block& other) const { return std::memcmp(data, other.data, 32) == 0; }
    bool operator!=(const Block& other) const { return !(*this == other); }
    bool operator<(const Block& other) const { return std::memcmp(data, other.data, 32) < 0; }
};

inline Block operator^(const Block& a, const Block& b) {
    Block res;
    for (int i = 0; i < 32; ++i) res.data[i] = a.data[i] ^ b.data[i];
    return res;
}

namespace std {
    template <> struct hash<Block> {
        std::size_t operator()(const Block& k) const {
            // 【修正】使用所有 32 字节进行哈希，使用 FNV-1a 风格的混合，避免冲突
            uint64_t h = 0xcbf29ce484222325ULL; // FNV offset basis
            const uint64_t* p = reinterpret_cast<const uint64_t*>(k.data);
            
            // 混合 4 个 64位块 (4 * 8 = 32 bytes)
            for (int i = 0; i < 4; ++i) {
                h ^= p[i];
                h *= 0x100000001b3ULL; // FNV prime
            }
            return static_cast<size_t>(h);
        }
    };
}

using KeyType = Block;
using LabelType = Block;
using IDType = uint64_t;
using KeywordType = uint64_t;
using PairTag = Block;

// --- Node for Topo Map ---
struct Node {
    // 非叶子节点在树中的序号  假如N_w是8，那么就从9开始
    int Node;
    int Cnt = 0;
    int Left = 0;
    int LeftNum = 0;
    int Right = 0;
    int RightNum = 0;
};

// --- Client State ---
struct ClientState {
    KeyType K_current;
    int cnt_i; //原来的N_w，记录插入到哪了
    int cnt_d;
    int sn;
    std::vector<LabelType> LastLocs; 
};

// --- Server Storage Types ---
struct EncryptedRecord {
    std::vector<unsigned char> C_val;
    Block D;
    bool hasD; 
};

struct UpdatePayload {
    LabelType L;
    EncryptedRecord Rec;
};

// --- OMAP Structures (New) ---
// Z parameter for Path ORAM
const int OMAP_Z = 4;

struct OMAP_Entry {
    PairTag key;    // The checking tag
    int value;      // n_leaf
    bool isEmpty;   // Dummy flag

    OMAP_Entry() : value(0), isEmpty(true) {}
};

struct OMAP_Bucket {
    std::array<OMAP_Entry, OMAP_Z> slots;
};

#endif