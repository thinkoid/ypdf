// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/model/crypt.hh>
#include <ypdf/model/doc.hh>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace ypdf::model {

namespace ast = ypdf::parser::ast;

namespace crypto {

namespace {

inline uint32_t rotl32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32u - n));
}

inline uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

inline uint64_t rotr64(uint64_t x, unsigned n)
{
    return (x >> n) | (x << (64u - n));
}

inline uint32_t load_le32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline void store_le32(uint8_t *p, uint32_t v)
{
    p[0] = uint8_t(v & 0xff);
    p[1] = uint8_t((v >> 8) & 0xff);
    p[2] = uint8_t((v >> 16) & 0xff);
    p[3] = uint8_t((v >> 24) & 0xff);
}

inline uint32_t load_be32(const uint8_t *p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline void store_be32(uint8_t *p, uint32_t v)
{
    p[0] = uint8_t((v >> 24) & 0xff);
    p[1] = uint8_t((v >> 16) & 0xff);
    p[2] = uint8_t((v >> 8) & 0xff);
    p[3] = uint8_t(v & 0xff);
}

inline uint64_t load_be64(const uint8_t *p)
{
    return (uint64_t(load_be32(p)) << 32) | uint64_t(load_be32(p + 4));
}

inline void store_be64(uint8_t *p, uint64_t v)
{
    store_be32(p, uint32_t(v >> 32));
    store_be32(p + 4, uint32_t(v & 0xffffffffu));
}

// ---------------------------------------------------------------------------
// MD5 (RFC 1321)
// ---------------------------------------------------------------------------

constexpr std::array< uint32_t, 64 > kMd5T = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
    0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
    0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
    0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
    0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};

constexpr std::array< unsigned, 64 > kMd5S = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
};

void md5_block(uint32_t state[4], const uint8_t block[64])
{
    uint32_t m[16];
    for (int i = 0; i < 16; ++i)
        m[i] = load_le32(block + i * 4);

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t f, g;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5 * i + 1) % 16;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) % 16;
        } else {
            f = c ^ (b | (~d));
            g = (7 * i) % 16;
        }
        const uint32_t tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + kMd5T[i] + m[g], kMd5S[i]);
        a = tmp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4)
// ---------------------------------------------------------------------------

constexpr std::array< uint32_t, 64 > kSha256K = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

void sha256_block(uint32_t h[8], const uint8_t block[64])
{
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = load_be32(block + i * 4);
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], k = h[7];

    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = k + S1 + ch + kSha256K[i] + w[i];
        const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;

        k = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

// ---------------------------------------------------------------------------
// SHA-384 / SHA-512 (FIPS 180-4)
// ---------------------------------------------------------------------------

constexpr std::array< uint64_t, 80 > kSha512K = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};

void sha512_block(uint64_t h[8], const uint8_t block[128])
{
    uint64_t w[80];
    for (int i = 0; i < 16; ++i)
        w[i] = load_be64(block + i * 8);
    for (int i = 16; i < 80; ++i) {
        const uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        const uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint64_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint64_t e = h[4], f = h[5], g = h[6], k = h[7];

    for (int i = 0; i < 80; ++i) {
        const uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const uint64_t ch = (e & f) ^ ((~e) & g);
        const uint64_t t1 = k + S1 + ch + kSha512K[i] + w[i];
        const uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint64_t t2 = S0 + maj;

        k = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

std::vector< uint8_t >
sha512_family(const uint64_t init[8], std::size_t out_bytes,
              const uint8_t *data, std::size_t len)
{
    uint64_t h[8];
    std::memcpy(h, init, sizeof h);

    std::size_t off = 0;
    while (off + 128 <= len) {
        sha512_block(h, data + off);
        off += 128;
    }

    uint8_t tail[256] = {};
    const std::size_t rem = len - off;
    if (rem)
        std::memcpy(tail, data + off, rem);
    tail[rem] = 0x80;

    const std::size_t total_blocks = (rem + 1 + 16 <= 128) ? 1 : 2;
    const std::size_t pad_len = total_blocks * 128;

    const uint64_t bit_lo = uint64_t(len) << 3;
    const uint64_t bit_hi = uint64_t(len) >> 61;
    store_be64(tail + pad_len - 16, bit_hi);
    store_be64(tail + pad_len - 8, bit_lo);

    for (std::size_t b = 0; b < total_blocks; ++b)
        sha512_block(h, tail + b * 128);

    std::vector< uint8_t > out(out_bytes);
    for (std::size_t i = 0; i < out_bytes / 8; ++i)
        store_be64(out.data() + i * 8, h[i]);
    return out;
}

// ---------------------------------------------------------------------------
// AES-128 / AES-256 (FIPS 197)
// ---------------------------------------------------------------------------

constexpr std::array< uint8_t, 256 > kAesSbox = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

constexpr std::array< uint8_t, 256 > kAesInvSbox = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d
};

inline uint8_t xtime(uint8_t x)
{
    return uint8_t((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

inline uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1)
            p ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return p;
}

struct aes_key_t
{
    int      nr = 0;
    uint32_t rk[60] = {};
};

bool aes_expand_key(const uint8_t *key, std::size_t key_len, aes_key_t &out)
{
    int nk = 0;
    if (key_len == 16) {
        nk = 4;
        out.nr = 10;
    } else if (key_len == 32) {
        nk = 8;
        out.nr = 14;
    } else {
        return false;
    }

    for (int i = 0; i < nk; ++i)
        out.rk[i] = load_be32(key + i * 4);

    static constexpr uint32_t rcon[10] = {
        0x01000000u, 0x02000000u, 0x04000000u, 0x08000000u, 0x10000000u,
        0x20000000u, 0x40000000u, 0x80000000u, 0x1b000000u, 0x36000000u
    };

    auto sub_word = [](uint32_t w) -> uint32_t {
        return (uint32_t(kAesSbox[(w >> 24) & 0xff]) << 24) |
               (uint32_t(kAesSbox[(w >> 16) & 0xff]) << 16) |
               (uint32_t(kAesSbox[(w >> 8) & 0xff]) << 8) |
               uint32_t(kAesSbox[w & 0xff]);
    };

    const int total = 4 * (out.nr + 1);
    for (int i = nk; i < total; ++i) {
        uint32_t tmp = out.rk[i - 1];
        if (i % nk == 0) {
            tmp = sub_word((tmp << 8) | (tmp >> 24)) ^ rcon[(i / nk) - 1];
        } else if (nk > 6 && (i % nk) == 4) {
            tmp = sub_word(tmp);
        }
        out.rk[i] = out.rk[i - nk] ^ tmp;
    }
    return true;
}

void add_round_key(uint8_t s[16], const uint32_t *rk)
{
    for (int c = 0; c < 4; ++c) {
        const uint32_t w = rk[c];
        s[c * 4 + 0] ^= uint8_t((w >> 24) & 0xff);
        s[c * 4 + 1] ^= uint8_t((w >> 16) & 0xff);
        s[c * 4 + 2] ^= uint8_t((w >> 8) & 0xff);
        s[c * 4 + 3] ^= uint8_t(w & 0xff);
    }
}

void aes_encrypt_block(const aes_key_t &k, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    std::memcpy(s, in, 16);
    add_round_key(s, k.rk);

    for (int r = 1; r <= k.nr; ++r) {
        // SubBytes
        for (int i = 0; i < 16; ++i)
            s[i] = kAesSbox[s[i]];

        // ShiftRows (column-major: index = col*4 + row)
        uint8_t t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t;
        t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;

        // MixColumns (except final round)
        if (r < k.nr) {
            for (int c = 0; c < 4; ++c) {
                const uint8_t a0 = s[c * 4 + 0], a1 = s[c * 4 + 1];
                const uint8_t a2 = s[c * 4 + 2], a3 = s[c * 4 + 3];
                const uint8_t xr = a0 ^ a1 ^ a2 ^ a3;
                s[c * 4 + 0] = a0 ^ xr ^ xtime(a0 ^ a1);
                s[c * 4 + 1] = a1 ^ xr ^ xtime(a1 ^ a2);
                s[c * 4 + 2] = a2 ^ xr ^ xtime(a2 ^ a3);
                s[c * 4 + 3] = a3 ^ xr ^ xtime(a3 ^ a0);
            }
        }

        add_round_key(s, k.rk + r * 4);
    }
    std::memcpy(out, s, 16);
}

void aes_decrypt_block(const aes_key_t &k, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    std::memcpy(s, in, 16);
    add_round_key(s, k.rk + k.nr * 4);

    for (int r = k.nr - 1; r >= 0; --r) {
        // InvShiftRows
        uint8_t t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t;
        t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;

        // InvSubBytes
        for (int i = 0; i < 16; ++i)
            s[i] = kAesInvSbox[s[i]];

        add_round_key(s, k.rk + r * 4);

        // InvMixColumns (except final round r == 0)
        if (r > 0) {
            for (int c = 0; c < 4; ++c) {
                const uint8_t a0 = s[c * 4 + 0], a1 = s[c * 4 + 1];
                const uint8_t a2 = s[c * 4 + 2], a3 = s[c * 4 + 3];
                s[c * 4 + 0] = gmul(a0, 0x0e) ^ gmul(a1, 0x0b) ^ gmul(a2, 0x0d) ^ gmul(a3, 0x09);
                s[c * 4 + 1] = gmul(a0, 0x09) ^ gmul(a1, 0x0e) ^ gmul(a2, 0x0b) ^ gmul(a3, 0x0d);
                s[c * 4 + 2] = gmul(a0, 0x0d) ^ gmul(a1, 0x09) ^ gmul(a2, 0x0e) ^ gmul(a3, 0x0b);
                s[c * 4 + 3] = gmul(a0, 0x0b) ^ gmul(a1, 0x0d) ^ gmul(a2, 0x09) ^ gmul(a3, 0x0e);
            }
        }
    }
    std::memcpy(out, s, 16);
}

} // namespace

std::vector< uint8_t >
md5(const uint8_t *data, std::size_t len)
{
    uint32_t state[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };

    std::size_t off = 0;
    while (off + 64 <= len) {
        md5_block(state, data + off);
        off += 64;
    }

    uint8_t tail[128] = {};
    const std::size_t rem = len - off;
    if (rem)
        std::memcpy(tail, data + off, rem);
    tail[rem] = 0x80;

    const std::size_t blocks = (rem + 1 + 8 <= 64) ? 1 : 2;
    const std::size_t pad_len = blocks * 64;
    const uint64_t bits = uint64_t(len) * 8;
    store_le32(tail + pad_len - 8, uint32_t(bits & 0xffffffffu));
    store_le32(tail + pad_len - 4, uint32_t(bits >> 32));

    for (std::size_t b = 0; b < blocks; ++b)
        md5_block(state, tail + b * 64);

    std::vector< uint8_t > out(16);
    for (int i = 0; i < 4; ++i)
        store_le32(out.data() + i * 4, state[i]);
    return out;
}

std::vector< uint8_t >
sha256(const uint8_t *data, std::size_t len)
{
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    std::size_t off = 0;
    while (off + 64 <= len) {
        sha256_block(h, data + off);
        off += 64;
    }

    uint8_t tail[128] = {};
    const std::size_t rem = len - off;
    if (rem)
        std::memcpy(tail, data + off, rem);
    tail[rem] = 0x80;

    const std::size_t blocks = (rem + 1 + 8 <= 64) ? 1 : 2;
    const std::size_t pad_len = blocks * 64;
    store_be64(tail + pad_len - 8, uint64_t(len) * 8);

    for (std::size_t b = 0; b < blocks; ++b)
        sha256_block(h, tail + b * 64);

    std::vector< uint8_t > out(32);
    for (int i = 0; i < 8; ++i)
        store_be32(out.data() + i * 4, h[i]);
    return out;
}

std::vector< uint8_t >
sha384(const uint8_t *data, std::size_t len)
{
    static constexpr uint64_t kInit[8] = {
        0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL,
        0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
        0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
        0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL
    };
    return sha512_family(kInit, 48, data, len);
}

std::vector< uint8_t >
sha512(const uint8_t *data, std::size_t len)
{
    static constexpr uint64_t kInit[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
        0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
        0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
    };
    return sha512_family(kInit, 64, data, len);
}

std::vector< uint8_t >
rc4(const uint8_t *key, std::size_t key_len, const uint8_t *data, std::size_t len)
{
    std::vector< uint8_t > out(len);
    if (key_len == 0 || len == 0)
        return out;

    uint8_t s[256];
    for (int i = 0; i < 256; ++i)
        s[i] = uint8_t(i);

    uint8_t j = 0;
    for (int i = 0; i < 256; ++i) {
        j = uint8_t(j + s[i] + key[i % key_len]);
        std::swap(s[i], s[j]);
    }

    uint8_t i = 0;
    j = 0;
    for (std::size_t k = 0; k < len; ++k) {
        i = uint8_t(i + 1);
        j = uint8_t(j + s[i]);
        std::swap(s[i], s[j]);
        const uint8_t ks = s[uint8_t(s[i] + s[j])];
        out[k] = data[k] ^ ks;
    }
    return out;
}

std::vector< uint8_t >
aes_cbc_encrypt_nopad(const uint8_t *key, std::size_t key_len,
                      const uint8_t iv[16],
                      const uint8_t *data, std::size_t len)
{
    aes_key_t k;
    if (!aes_expand_key(key, key_len, k) || (len % 16) != 0)
        return {};

    std::vector< uint8_t > out(len);
    uint8_t prev[16];
    std::memcpy(prev, iv, 16);

    for (std::size_t off = 0; off < len; off += 16) {
        uint8_t blk[16];
        for (int i = 0; i < 16; ++i)
            blk[i] = data[off + i] ^ prev[i];
        aes_encrypt_block(k, blk, out.data() + off);
        std::memcpy(prev, out.data() + off, 16);
    }
    return out;
}

std::vector< uint8_t >
aes_cbc_decrypt_nopad(const uint8_t *key, std::size_t key_len,
                      const uint8_t iv[16],
                      const uint8_t *data, std::size_t len)
{
    aes_key_t k;
    if (!aes_expand_key(key, key_len, k) || (len % 16) != 0)
        return {};

    std::vector< uint8_t > out(len);
    uint8_t prev[16];
    std::memcpy(prev, iv, 16);

    for (std::size_t off = 0; off < len; off += 16) {
        uint8_t dec[16];
        aes_decrypt_block(k, data + off, dec);
        for (int i = 0; i < 16; ++i)
            out[off + i] = dec[i] ^ prev[i];
        std::memcpy(prev, data + off, 16);
    }
    return out;
}

std::vector< uint8_t >
aes_cbc_encrypt_pkcs7(const uint8_t *key, std::size_t key_len,
                      const uint8_t iv[16],
                      const uint8_t *data, std::size_t len)
{
    const std::size_t pad = 16 - (len % 16);
    std::vector< uint8_t > padded(len + pad, uint8_t(pad));
    if (len)
        std::memcpy(padded.data(), data, len);

    auto ct = aes_cbc_encrypt_nopad(key, key_len, iv, padded.data(), padded.size());
    if (ct.empty())
        return {};

    std::vector< uint8_t > out(16 + ct.size());
    std::memcpy(out.data(), iv, 16);
    std::memcpy(out.data() + 16, ct.data(), ct.size());
    return out;
}

std::vector< uint8_t >
aes_cbc_decrypt_pkcs7(const uint8_t *key, std::size_t key_len,
                      const uint8_t *data, std::size_t len)
{
    if (len < 32)
        return {};

    const uint8_t *iv = data;
    const std::size_t ct_len = ((len - 16) / 16) * 16;
    if (ct_len == 0)
        return {};

    auto out = aes_cbc_decrypt_nopad(key, key_len, iv, data + 16, ct_len);
    if (out.empty())
        return {};

    const uint8_t pad = out.back();
    if (pad >= 1 && pad <= 16 && pad <= out.size()) {
        bool valid = true;
        for (std::size_t i = 0; i < pad; ++i) {
            if (out[out.size() - 1 - i] != pad) {
                valid = false;
                break;
            }
        }
        if (valid)
            out.resize(out.size() - pad);
    }
    return out;
}

// ISO 32000-2 §7.6.4.3.4 Algorithm 2.B (hardened password hash for R=6).
std::vector< uint8_t >
compute_hash_r6(std::string_view pwd, const uint8_t salt[8],
                const uint8_t *udata, std::size_t ulen)
{
    if (pwd.size() > 127)
        pwd = pwd.substr(0, 127);

    std::vector< uint8_t > init;
    init.reserve(pwd.size() + 8 + ulen);
    init.insert(init.end(), pwd.begin(), pwd.end());
    init.insert(init.end(), salt, salt + 8);
    if (udata && ulen)
        init.insert(init.end(), udata, udata + ulen);

    std::vector< uint8_t > k = sha256(init.data(), init.size());
    std::vector< uint8_t > k1;

    int round = 0;
    uint8_t last_byte = 0;
    do {
        ++round;

        const std::size_t unit = pwd.size() + k.size() + ulen;
        k1.clear();
        k1.reserve(unit * 64);
        for (int r = 0; r < 64; ++r) {
            k1.insert(k1.end(), pwd.begin(), pwd.end());
            k1.insert(k1.end(), k.begin(), k.end());
            if (udata && ulen)
                k1.insert(k1.end(), udata, udata + ulen);
        }

        const auto e = aes_cbc_encrypt_nopad(k.data(), 16, k.data() + 16,
                                             k1.data(), k1.size());
        if (e.size() < 16)
            return {};

        // E[0..15] as big-endian unsigned integer mod 3.
        unsigned mod3 = 0;
        for (int i = 0; i < 16; ++i)
            mod3 = (mod3 * 256u + e[i]) % 3u;

        if (mod3 == 0)
            k = sha256(e.data(), e.size());
        else if (mod3 == 1)
            k = sha384(e.data(), e.size());
        else
            k = sha512(e.data(), e.size());

        last_byte = e.back();
    } while (round < 64 || last_byte > round - 32);

    k.resize(32);
    return k;
}

} // namespace crypto

// ---------------------------------------------------------------------------
// Standard Security Handler (ISO 32000-1 §7.6.3, ISO 32000-2 §7.6.4)
// ---------------------------------------------------------------------------

namespace {

constexpr uint8_t kPdfPadding[32] = {
    0x28, 0xbf, 0x4e, 0x5e, 0x4e, 0x75, 0x8a, 0x41,
    0x64, 0x00, 0x4e, 0x56, 0xff, 0xfa, 0x01, 0x08,
    0x2e, 0x2e, 0x00, 0xb6, 0xd0, 0x68, 0x3e, 0x80,
    0x2f, 0x0c, 0xa9, 0xfe, 0x64, 0x53, 0x69, 0x7a
};

std::array< uint8_t, 32 >
pad_password(std::string_view pwd)
{
    std::array< uint8_t, 32 > out;
    const std::size_t n = std::min< std::size_t >(pwd.size(), 32);
    for (std::size_t i = 0; i < n; ++i)
        out[i] = static_cast< uint8_t >(pwd[i]);
    if (n < 32)
        std::memcpy(out.data() + n, kPdfPadding, 32 - n);
    return out;
}

// ISO 32000-1 Algorithm 2: compute file encryption key for R=2..4.
std::vector< uint8_t >
derive_file_key_r24(std::string_view user_pwd, const std::string &o_val,
                    int32_t perms, const std::string &id0,
                    int key_len, int r, bool encrypt_metadata)
{
    const auto padded = pad_password(user_pwd);

    std::vector< uint8_t > buf;
    buf.reserve(32 + 32 + 4 + id0.size() + 4);
    buf.insert(buf.end(), padded.begin(), padded.end());
    buf.insert(buf.end(),
               reinterpret_cast< const uint8_t * >(o_val.data()),
               reinterpret_cast< const uint8_t * >(o_val.data()) + 32);

    const uint32_t p = static_cast< uint32_t >(perms);
    buf.push_back(uint8_t(p & 0xff));
    buf.push_back(uint8_t((p >> 8) & 0xff));
    buf.push_back(uint8_t((p >> 16) & 0xff));
    buf.push_back(uint8_t((p >> 24) & 0xff));

    buf.insert(buf.end(),
               reinterpret_cast< const uint8_t * >(id0.data()),
               reinterpret_cast< const uint8_t * >(id0.data()) + id0.size());

    if (r >= 4 && !encrypt_metadata) {
        buf.push_back(0xff);
        buf.push_back(0xff);
        buf.push_back(0xff);
        buf.push_back(0xff);
    }

    auto digest = crypto::md5(buf.data(), buf.size());
    if (r >= 3) {
        for (int i = 0; i < 50; ++i)
            digest = crypto::md5(digest.data(), std::size_t(key_len));
    }
    digest.resize(std::size_t(key_len));
    return digest;
}

// ISO 32000-1 Algorithm 6: check user password against /U for R=2..4.
bool
check_user_r24(std::string_view pwd, const std::string &o_val,
               const std::string &u_val, int32_t perms, const std::string &id0,
               int key_len, int r, bool encrypt_metadata,
               std::vector< uint8_t > &file_key)
{
    auto fk = derive_file_key_r24(pwd, o_val, perms, id0, key_len, r, encrypt_metadata);

    if (r == 2) {
        const auto u_calc = crypto::rc4(fk.data(), fk.size(), kPdfPadding, 32);
        if (std::memcmp(u_calc.data(), u_val.data(), 32) == 0) {
            file_key = std::move(fk);
            return true;
        }
        return false;
    }

    // R=3, 4 (Algorithm 5)
    std::vector< uint8_t > seed(kPdfPadding, kPdfPadding + 32);
    seed.insert(seed.end(),
                reinterpret_cast< const uint8_t * >(id0.data()),
                reinterpret_cast< const uint8_t * >(id0.data()) + id0.size());

    auto hash = crypto::md5(seed.data(), seed.size());
    auto u_calc = crypto::rc4(fk.data(), fk.size(), hash.data(), hash.size());

    std::vector< uint8_t > tmp_key(fk.size());
    for (int i = 1; i <= 19; ++i) {
        for (std::size_t j = 0; j < fk.size(); ++j)
            tmp_key[j] = fk[j] ^ uint8_t(i);
        u_calc = crypto::rc4(tmp_key.data(), tmp_key.size(),
                             u_calc.data(), u_calc.size());
    }

    if (std::memcmp(u_calc.data(), u_val.data(), 16) == 0) {
        file_key = std::move(fk);
        return true;
    }
    return false;
}

// ISO 32000-1 Algorithm 7: authenticate owner password for R=2..4.
bool
check_owner_r24(std::string_view pwd, const std::string &o_val,
                const std::string &u_val, int32_t perms, const std::string &id0,
                int key_len, int r, bool encrypt_metadata,
                std::vector< uint8_t > &file_key)
{
    const auto padded = pad_password(pwd);
    auto digest = crypto::md5(padded.data(), padded.size());
    if (r >= 3) {
        for (int i = 0; i < 50; ++i)
            digest = crypto::md5(digest.data(), digest.size());
    }
    digest.resize(std::size_t(key_len));

    std::vector< uint8_t > user_pwd(
        reinterpret_cast< const uint8_t * >(o_val.data()),
        reinterpret_cast< const uint8_t * >(o_val.data()) + 32);

    if (r == 2) {
        user_pwd = crypto::rc4(digest.data(), digest.size(),
                               user_pwd.data(), user_pwd.size());
    } else {
        std::vector< uint8_t > tmp_key(digest.size());
        for (int i = 19; i >= 0; --i) {
            for (std::size_t j = 0; j < digest.size(); ++j)
                tmp_key[j] = digest[j] ^ uint8_t(i);
            user_pwd = crypto::rc4(tmp_key.data(), tmp_key.size(),
                                   user_pwd.data(), user_pwd.size());
        }
    }

    const std::string_view up(reinterpret_cast< const char * >(user_pwd.data()),
                              user_pwd.size());
    return check_user_r24(up, o_val, u_val, perms, id0, key_len, r,
                          encrypt_metadata, file_key);
}

// ISO 32000-2 §7.6.4.3.3 Algorithm 2.A (R=5 and R=6).
bool
check_r56(std::string_view pwd, int r,
          const std::string &o_val, const std::string &u_val,
          const std::string &oe_val, const std::string &ue_val,
          std::vector< uint8_t > &file_key)
{
    if (u_val.size() < 48 || o_val.size() < 48 ||
        ue_val.size() < 32 || oe_val.size() < 32)
        return false;

    if (pwd.size() > 127)
        pwd = pwd.substr(0, 127);

    const auto *ub = reinterpret_cast< const uint8_t * >(u_val.data());
    const auto *ob = reinterpret_cast< const uint8_t * >(o_val.data());
    const auto *ueb = reinterpret_cast< const uint8_t * >(ue_val.data());
    const auto *oeb = reinterpret_cast< const uint8_t * >(oe_val.data());
    const uint8_t zero_iv[16] = {};

    auto hash_fn = [r](std::string_view p, const uint8_t salt[8],
                       const uint8_t *ud, std::size_t ulen) -> std::vector< uint8_t > {
        if (r == 6)
            return crypto::compute_hash_r6(p, salt, ud, ulen);
        std::vector< uint8_t > buf;
        buf.reserve(p.size() + 8 + ulen);
        buf.insert(buf.end(), p.begin(), p.end());
        buf.insert(buf.end(), salt, salt + 8);
        if (ud && ulen)
            buf.insert(buf.end(), ud, ud + ulen);
        return crypto::sha256(buf.data(), buf.size());
    };

    // 1. Check user password
    const auto u_check = hash_fn(pwd, ub + 32, nullptr, 0);
    if (u_check.size() == 32 && std::memcmp(u_check.data(), ub, 32) == 0) {
        const auto k_enc = hash_fn(pwd, ub + 40, nullptr, 0);
        auto fk = crypto::aes_cbc_decrypt_nopad(k_enc.data(), 32, zero_iv, ueb, 32);
        if (fk.size() == 32) {
            file_key = std::move(fk);
            return true;
        }
    }

    // 2. Check owner password
    const auto o_check = hash_fn(pwd, ob + 32, ub, 48);
    if (o_check.size() == 32 && std::memcmp(o_check.data(), ob, 32) == 0) {
        const auto k_enc = hash_fn(pwd, ob + 40, ub, 48);
        auto fk = crypto::aes_cbc_decrypt_nopad(k_enc.data(), 32, zero_iv, oeb, 32);
        if (fk.size() == 32) {
            file_key = std::move(fk);
            return true;
        }
    }

    return false;
}

crypt_method_t
parse_cfm(const ast::name_t &cfm)
{
    if (cfm == "/None")
        return crypt_method_t::none;
    if (cfm == "/V2")
        return crypt_method_t::rc4;
    if (cfm == "/AESV2")
        return crypt_method_t::aes128;
    if (cfm == "/AESV3")
        return crypt_method_t::aes256;
    return crypt_method_t::none;
}

// Encode decrypted bytes into a canonical PDF literal string lexeme "(...)"
// so ast::decode_string() reproduces the exact plaintext bytes losslessly.
ast::string_t
encode_decrypted_string(const std::string &bytes)
{
    std::string out;
    out.reserve(bytes.size() + 2);
    out.push_back('(');
    for (unsigned char c : bytes) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '(':  out += "\\(";  break;
        case ')':  out += "\\)";  break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (c < 0x20 || c >= 0x7f) {
                char oct[5];
                std::snprintf(oct, sizeof oct, "\\%03o", unsigned(c));
                out += oct;
            } else {
                out.push_back(static_cast< char >(c));
            }
            break;
        }
    }
    out.push_back(')');
    return ast::string_t(std::move(out));
}

// Derive per-object key for V=1..4 (ISO 32000-1 Algorithm 1).
std::vector< uint8_t >
derive_obj_key_r24(const crypt_t &ctx, int obj_num, int gen_num, bool is_aes)
{
    std::vector< uint8_t > buf;
    buf.reserve(ctx.file_key.size() + 9);
    buf.insert(buf.end(), ctx.file_key.begin(), ctx.file_key.end());
    buf.push_back(uint8_t(obj_num & 0xff));
    buf.push_back(uint8_t((obj_num >> 8) & 0xff));
    buf.push_back(uint8_t((obj_num >> 16) & 0xff));
    buf.push_back(uint8_t(gen_num & 0xff));
    buf.push_back(uint8_t((gen_num >> 8) & 0xff));
    if (is_aes) {
        buf.push_back(0x73); // 's'
        buf.push_back(0x41); // 'A'
        buf.push_back(0x6c); // 'l'
        buf.push_back(0x54); // 'T'
    }

    auto digest = crypto::md5(buf.data(), buf.size());
    const std::size_t out_len = std::min< std::size_t >(ctx.file_key.size() + 5, 16);
    digest.resize(out_len);
    return digest;
}

} // namespace

crypt_status_t
init_crypt(doc_t &doc, std::string_view password, std::optional< crypt_t > &out)
{
    out.reset();

    const ast::obj_t *enc_entry = ast::lookup(doc.trailer, "/Encrypt");
    if (!enc_entry || ast::is< ast::null_t >(*enc_entry))
        return crypt_status_t::unencrypted;

    int enc_obj_num = -1;
    if (const auto *ref = ast::get_if< ast::ref_t >(*enc_entry))
        enc_obj_num = ref->num;

    const ast::obj_t *enc_resolved = resolve(doc, *enc_entry);
    if (!enc_resolved || ast::is< ast::null_t >(*enc_resolved))
        return crypt_status_t::unencrypted;

    const auto *enc = ast::get_if< ast::dict_t >(*enc_resolved);
    if (!enc)
        return crypt_status_t::unsupported;

    const auto *filter = resolve_if< ast::name_t >(doc, *enc, "/Filter");
    if (!filter || *filter != "/Standard")
        return crypt_status_t::unsupported;

    const int *vp = resolve_if< int >(doc, *enc, "/V");
    const int *rp = resolve_if< int >(doc, *enc, "/R");
    if (!vp || !rp)
        return crypt_status_t::unsupported;

    const int v = *vp;
    const int r = *rp;
    if ((v != 1 && v != 2 && v != 4 && v != 5) || r < 2 || r > 6)
        return crypt_status_t::unsupported;

    crypt_t ctx;
    ctx.v = v;
    ctx.r = r;
    ctx.encrypt_obj_num = enc_obj_num;
    ctx.filters["/Identity"] = crypt_method_t::none;

    if (const int *pp = resolve_if< int >(doc, *enc, "/P"))
        ctx.permissions = int32_t(*pp);

    if (const bool *em = resolve_if< bool >(doc, *enc, "/EncryptMetadata"))
        ctx.encrypt_metadata = *em;

    // Key length in bytes.
    int bits = 40;
    if (v == 5) {
        bits = 256;
    } else if (v == 4) {
        bits = 128;
        if (const int *lp = resolve_if< int >(doc, *enc, "/Length"))
            bits = *lp;
    } else if (v == 2) {
        bits = 40;
        if (const int *lp = resolve_if< int >(doc, *enc, "/Length"))
            bits = *lp;
    }

    // Parse /CF, /StmF, /StrF for V=4 and V=5.
    if (v == 1 || v == 2) {
        ctx.stm_method = crypt_method_t::rc4;
        ctx.str_method = crypt_method_t::rc4;
    } else {
        if (const auto *cf = resolve_if< ast::dict_t >(doc, *enc, "/CF")) {
            for (const auto &[k, val] : *cf) {
                const auto *cfd = resolve_if< ast::dict_t >(doc, val);
                if (!cfd)
                    continue;
                crypt_method_t m = crypt_method_t::none;
                if (const auto *cfm = resolve_if< ast::name_t >(doc, *cfd, "/CFM"))
                    m = parse_cfm(*cfm);
                ctx.filters[std::string(k)] = m;

                if (const int *cflen = resolve_if< int >(doc, *cfd, "/Length");
                    cflen && *cflen > 0) {
                    // ISO 32000-1 Table 25: /Length inside /CF entry is in bytes
                    // (e.g. 16 for AES-128, 32 for AES-256); tolerate bit counts
                    // (> 32) from non-conforming writers.
                    if (*cflen <= 32)
                        bits = *cflen * 8;
                    else
                        bits = *cflen;
                }
            }
        }

        std::string stmf = "/Identity";
        std::string strf = "/Identity";
        if (const auto *n = resolve_if< ast::name_t >(doc, *enc, "/StmF"))
            stmf = std::string(*n);
        if (const auto *n = resolve_if< ast::name_t >(doc, *enc, "/StrF"))
            strf = std::string(*n);

        if (const auto it = ctx.filters.find(stmf); it != ctx.filters.end())
            ctx.stm_method = it->second;
        if (const auto it = ctx.filters.find(strf); it != ctx.filters.end())
            ctx.str_method = it->second;
    }

    if (bits < 40 || bits > 256 || (bits % 8) != 0)
        return crypt_status_t::unsupported;
    ctx.key_length = bits / 8;

    const auto *o_str = resolve_if< ast::string_t >(doc, *enc, "/O");
    const auto *u_str = resolve_if< ast::string_t >(doc, *enc, "/U");
    if (!o_str || !u_str)
        return crypt_status_t::unsupported;

    const std::string o_val = ast::decode_string(*o_str);
    const std::string u_val = ast::decode_string(*u_str);

    // First element of trailer /ID (if present).
    std::string id0;
    if (const auto *id_arr = resolve_if< ast::array_t >(doc, doc.trailer, "/ID");
        id_arr && !id_arr->empty()) {
        if (const auto *s0 = resolve_if< ast::string_t >(doc, (*id_arr)[0]))
            id0 = ast::decode_string(*s0);
    }

    bool authed = false;
    if (r <= 4) {
        if (o_val.size() < 32 || u_val.size() < 32)
            return crypt_status_t::unsupported;

        authed = check_user_r24(password, o_val, u_val, ctx.permissions, id0,
                                ctx.key_length, r, ctx.encrypt_metadata,
                                ctx.file_key) ||
                 check_owner_r24(password, o_val, u_val, ctx.permissions, id0,
                                 ctx.key_length, r, ctx.encrypt_metadata,
                                 ctx.file_key);
    } else {
        const auto *oe_str = resolve_if< ast::string_t >(doc, *enc, "/OE");
        const auto *ue_str = resolve_if< ast::string_t >(doc, *enc, "/UE");
        if (!oe_str || !ue_str)
            return crypt_status_t::unsupported;

        const std::string oe_val = ast::decode_string(*oe_str);
        const std::string ue_val = ast::decode_string(*ue_str);
        authed = check_r56(password, r, o_val, u_val, oe_val, ue_val,
                           ctx.file_key);
    }

    if (!authed)
        return crypt_status_t::bad_password;

    out = std::move(ctx);
    return crypt_status_t::ok;
}

std::string
decrypt_bytes(const crypt_t &ctx, crypt_method_t method,
              int obj_num, int gen_num, std::string_view data)
{
    if (method == crypt_method_t::none || data.empty())
        return std::string(data);

    const auto *bytes = reinterpret_cast< const uint8_t * >(data.data());
    std::vector< uint8_t > plain;

    switch (method) {
    case crypt_method_t::rc4: {
        const auto key = derive_obj_key_r24(ctx, obj_num, gen_num, false);
        plain = crypto::rc4(key.data(), key.size(), bytes, data.size());
        break;
    }
    case crypt_method_t::aes128: {
        const auto key = derive_obj_key_r24(ctx, obj_num, gen_num, true);
        plain = crypto::aes_cbc_decrypt_pkcs7(key.data(), key.size(),
                                              bytes, data.size());
        break;
    }
    case crypt_method_t::aes256: {
        plain = crypto::aes_cbc_decrypt_pkcs7(ctx.file_key.data(),
                                              ctx.file_key.size(),
                                              bytes, data.size());
        break;
    }
    case crypt_method_t::none:
        return std::string(data);
    }

    return std::string(reinterpret_cast< const char * >(plain.data()),
                       plain.size());
}

void
decrypt_obj(const crypt_t &ctx, int obj_num, int gen_num, ast::obj_t &obj)
{
    if (ctx.str_method == crypt_method_t::none)
        return;

    if (auto *s = ast::get_if< ast::string_t >(obj)) {
        const std::string ct = ast::decode_string(*s);
        const std::string pt = decrypt_bytes(ctx, ctx.str_method, obj_num, gen_num, ct);
        *s = encode_decrypted_string(pt);
    } else if (auto *a = ast::get_if< ast::array_t >(obj)) {
        for (auto &elem : *a)
            decrypt_obj(ctx, obj_num, gen_num, elem);
    } else if (auto *d = ast::get_if< ast::dict_t >(obj)) {
        for (auto &[k, v] : *d)
            decrypt_obj(ctx, obj_num, gen_num, v);
    }
}

crypt_method_t
stream_crypt_method(const crypt_t &ctx, doc_t &doc, const ast::dict_t &dict)
{
    if (const auto *type = ast::get_if< ast::name_t >(dict, "/Type")) {
        if (*type == "/XRef")
            return crypt_method_t::none;
        if (*type == "/Metadata" && !ctx.encrypt_metadata)
            return crypt_method_t::none;
    }

    // Check for explicit /Filter /Crypt (ISO 32000-1 §7.4.10).
    const ast::obj_t *f = ast::lookup(dict, "/Filter");
    if (!f)
        f = ast::lookup(dict, "/F");

    if (f) {
        const ast::obj_t *fr = resolve(doc, *f);
        bool first_is_crypt = false;
        if (fr) {
            if (const auto *n = ast::get_if< ast::name_t >(*fr))
                first_is_crypt = (*n == "/Crypt");
            else if (const auto *arr = ast::get_if< ast::array_t >(*fr);
                     arr && !arr->empty()) {
                if (const auto *n0 = resolve_if< ast::name_t >(doc, (*arr)[0]))
                    first_is_crypt = (*n0 == "/Crypt");
            }
        }

        if (first_is_crypt) {
            std::string cf_name = "/Identity";
            const ast::obj_t *dp = ast::lookup(dict, "/DecodeParms");
            if (!dp)
                dp = ast::lookup(dict, "/DP");
            if (dp) {
                const ast::obj_t *dpr = resolve(doc, *dp);
                const ast::dict_t *pd = nullptr;
                if (dpr) {
                    if (const auto *d = ast::get_if< ast::dict_t >(*dpr))
                        pd = d;
                    else if (const auto *arr = ast::get_if< ast::array_t >(*dpr);
                             arr && !arr->empty())
                        pd = resolve_if< ast::dict_t >(doc, (*arr)[0]);
                }
                if (pd) {
                    if (const auto *nm = resolve_if< ast::name_t >(doc, *pd, "/Name"))
                        cf_name = std::string(*nm);
                }
            }

            if (const auto it = ctx.filters.find(cf_name); it != ctx.filters.end())
                return it->second;
            return crypt_method_t::none;
        }
    }

    return ctx.stm_method;
}

} // namespace ypdf::model
