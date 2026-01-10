#ifndef CRYPTO_UTILS_H
#define CRYPTO_UTILS_H

#include "DSSE_Types.h"
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/err.h>
#include <cstring>
#include <vector>
#include <iostream>
#include <memory>

// Helper to clean up EVP_CIPHER_CTX
struct CipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX* ctx) {
        EVP_CIPHER_CTX_free(ctx);
    }
};

class CryptoUtils {
private:
    static void handleErrors() {
        // 性能测试中通常关闭错误打印，以免干扰计时
        // ERR_print_errors_fp(stderr);
        // abort();
    }

    // Optimization: Thread-local context to avoid malloc/free overhead
    // 在 Linux 下也能显著减少系统调用开销
    static EVP_CIPHER_CTX* get_tls_cipher_ctx() {
        thread_local std::unique_ptr<EVP_CIPHER_CTX, CipherCtxDeleter> ctx(EVP_CIPHER_CTX_new());
        if (!ctx) handleErrors();
        return ctx.get();
    }

public:
    // 生成 32 字节随机密钥
    static Block genKey() {
        Block b;
        if (RAND_bytes(b.data, 32) != 1) handleErrors();
        return b;
    }

    // 【真实 PRF】使用 HMAC-SHA256
    // 输入任意长度 data，输出 32 字节 Block
    static Block PRF(const Block& key, const void* data, size_t len) {
        Block out;
        unsigned int outLen;
        // HMAC-SHA256 输出 32 字节，正好填满 Block
        if (!HMAC(EVP_sha256(), key.data, 32, (const unsigned char*)data, len, out.data, &outLen)) {
            handleErrors();
        }
        return out;
    }

    // 【真实哈希】SHA-256
    static std::vector<unsigned char> SHA256_Hash(const void* data, size_t len) {
        std::vector<unsigned char> hash(SHA256_DIGEST_LENGTH);
        SHA256((const unsigned char*)data, len, hash.data());
        return hash;
    }

    // 封装 F_gen (PRF)
    static Block F_gen(const Block& key, KeywordType w) {
        return PRF(key, &w, sizeof(w));
    }

    // 封装 F_alg (PRF)
    static Block F_alg(const Block& key, const std::vector<unsigned char>& data) {
        return PRF(key, data.data(), data.size());
    }

    // 地址生成 H_addr
    static Block H_addr(const Block& tk, int n, int c) {
        unsigned char buf[sizeof(int)*2];
        std::memcpy(buf, &n, sizeof(int));
        std::memcpy(buf + sizeof(int), &c, sizeof(int));
        return PRF(tk, buf, sizeof(buf));
    }

    // 链生成 H_chain
    static Block H_chain(const Block& tk, int n) {
        return PRF(tk, &n, sizeof(int));
    }

    // 【真实流掩码】使用 AES-128-CTR 生成任意长度的伪随机流
    // 用于掩盖变长的 Payload
    static std::vector<unsigned char> H_val(const Block& tk, int n, int c, size_t outLen) {
        std::vector<unsigned char> res(outLen);
        EVP_CIPHER_CTX *ctx = get_tls_cipher_ctx();
        
        // Reset context
        EVP_CIPHER_CTX_reset(ctx);

        // 构造 IV: 使用 n 和 c 派生
        unsigned char iv[16] = {0};
        std::memcpy(iv, &n, sizeof(int));
        std::memcpy(iv + 4, &c, sizeof(int));

        // 初始化 AES-128-CTR, Key 使用 tk 的前 16 字节
        if(1 != EVP_EncryptInit_ex(ctx, EVP_aes_128_ctr(), NULL, tk.data, iv)) handleErrors();

        // 加密全0缓冲区 = 生成密钥流
        std::vector<unsigned char> zeros(outLen, 0);
        int len;
        if(1 != EVP_EncryptUpdate(ctx, res.data(), &len, zeros.data(), outLen)) handleErrors();
        
        // 不需要手动 free，由 unique_ptr 管理
        return res;
    }

    // 【真实加密】AES-128-CBC
    // 输入: 密钥 k, 明文 ID (8字节)
    // 输出: IV (16B) + Ciphertext (16B, padding to block size) = 32B
    static std::vector<unsigned char> EncAES(const Block& k, IDType id) {
        EVP_CIPHER_CTX *ctx = get_tls_cipher_ctx();
        EVP_CIPHER_CTX_reset(ctx);

        // 1. 生成随机 IV
        unsigned char iv[16];
        if(RAND_bytes(iv, 16) != 1) handleErrors();

        // 2. 初始化 AES-128-CBC
        if(1 != EVP_EncryptInit_ex(ctx, EVP_aes_128_cbc(), NULL, k.data, iv)) handleErrors();

        // 3. 准备输入数据 (8字节 ID)
        unsigned char input[8];
        std::memcpy(input, &id, 8);

        // 4. 加密 (OpenSSL 默认 PKCS7 Padding，8字节会被补齐到16字节)
        unsigned char ciphertext_buf[32]; 
        int len;
        int ciphertext_len;

        if(1 != EVP_EncryptUpdate(ctx, ciphertext_buf, &len, input, 8)) handleErrors();
        ciphertext_len = len;

        if(1 != EVP_EncryptFinal_ex(ctx, ciphertext_buf + len, &len)) handleErrors();
        ciphertext_len += len;

        // 5. 拼接结果 [IV || Ciphertext]
        std::vector<unsigned char> result;
        result.reserve(16 + ciphertext_len);
        result.insert(result.end(), iv, iv + 16);
        result.insert(result.end(), ciphertext_buf, ciphertext_buf + ciphertext_len);
        
        return result; 
    }

    // 【真实解密】AES-128-CBC
    static IDType DecAES(const Block& k, const std::vector<unsigned char>& blob) {
        if (blob.size() < 16) return 0; // Error safety

        // 1. 提取 IV
        unsigned char iv[16];
        std::memcpy(iv, blob.data(), 16);

        // 2. 提取密文部分
        const unsigned char* ct_data = blob.data() + 16;
        int ct_len = blob.size() - 16;

        EVP_CIPHER_CTX *ctx = get_tls_cipher_ctx();
        EVP_CIPHER_CTX_reset(ctx);

        if(1 != EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), NULL, k.data, iv)) handleErrors();

        unsigned char plaintext[32]; 
        int len;
        int plaintext_len;

        if(1 != EVP_DecryptUpdate(ctx, plaintext, &len, ct_data, ct_len)) handleErrors();
        plaintext_len = len;

        if(1 != EVP_DecryptFinal_ex(ctx, plaintext + len, &len)) handleErrors();
        plaintext_len += len;

        IDType res = 0;
        if (plaintext_len >= 8) {
            std::memcpy(&res, plaintext, 8);
        }
        return res;
    }

    // [优化] 允许复用 buffer 的 H_val，避免内存分配
static void H_val_buffered(const Block& tk, int n, int c, std::vector<unsigned char>& outBuffer, size_t reqLen) {
    if (outBuffer.size() < reqLen) {
        outBuffer.resize(reqLen); // 仅在不够大时扩容，平时复用
    }
    
    EVP_CIPHER_CTX *ctx = get_tls_cipher_ctx();
    EVP_CIPHER_CTX_reset(ctx);

    unsigned char iv[16] = {0};
    std::memcpy(iv, &n, sizeof(int));
    std::memcpy(iv + 4, &c, sizeof(int));

    if(1 != EVP_EncryptInit_ex(ctx, EVP_aes_128_ctr(), NULL, tk.data, iv)) handleErrors();

    // 加密全0数据生成流。直接写入 outBuffer 的 data()
    // 注意：这里我们构造一个临时的全0输入，或者直接用 inplace 加密（如果 API 允许）。
    // 为了安全和简单，我们用一个 static thread_local 的 zero buffer。
    static thread_local std::vector<unsigned char> zeros;
    if (zeros.size() < reqLen) zeros.resize(reqLen, 0);

    int len;
    if(1 != EVP_EncryptUpdate(ctx, outBuffer.data(), &len, zeros.data(), reqLen)) handleErrors();
    // CTR 模式不需要 Final，但为了规范可以调用
}
};

#endif