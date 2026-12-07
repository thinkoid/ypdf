// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_MODEL_CRYPT_HH
#define YPDF_MODEL_CRYPT_HH

// Standard PDF security handler (ISO 32000-1 §7.6, ISO 32000-2 §7.6.4):
// supports /Filter /Standard with V=1..5 and R=2..6 (RC4-40/128, AES-128-CBC,
// and AES-256-CBC including R=6 hardened key derivation Algorithm 2.A / 2.B).
// Self-contained crypto primitives (RC4, MD5, SHA-256/384/512, AES-128/256)
// keep libypdf free of extra dependencies.

#include <ypdf/parser/ast.hh>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ypdf::model {

struct doc_t;

enum class crypt_method_t
{
    none,
    rc4,
    aes128,
    aes256
};

enum class crypt_status_t
{
    unencrypted,
    ok,
    bad_password,
    unsupported
};

struct crypt_t
{
    int            v = 0;
    int            r = 0;
    int            key_length = 0; // file encryption key length in bytes (5..32)
    int32_t        permissions = 0;
    bool           encrypt_metadata = true;
    crypt_method_t stm_method = crypt_method_t::none;
    crypt_method_t str_method = crypt_method_t::none;
    int            encrypt_obj_num = -1; // /Encrypt object num (never decrypted)
    std::unordered_map< std::string, crypt_method_t > filters; // /CF table
    std::vector< uint8_t > file_key;
};

// Parse /Encrypt from doc.trailer and authenticate <password> (empty string
// by default for permissions-locked PDFs).  On crypt_status_t::ok, <out> holds
// the derived crypt_t; on unencrypted, <out> is left empty.
crypt_status_t init_crypt(doc_t &doc, std::string_view password,
                          std::optional< crypt_t > &out);

// Decrypt a raw byte buffer (string payload or stream payload) belonging to
// indirect object (obj_num, gen_num) using <method>.
std::string decrypt_bytes(const crypt_t &ctx, crypt_method_t method,
                          int obj_num, int gen_num, std::string_view data);

// Recursively decrypt all ast::string_t values inside <obj> (dicts, arrays,
// strings; does not touch ast::stream_t) using ctx.str_method.
void decrypt_obj(const crypt_t &ctx, int obj_num, int gen_num,
                 parser::ast::obj_t &obj);

// Determine the effective crypt method for a stream given its dictionary
// (respecting /Type /XRef, /Type /Metadata + /EncryptMetadata, and /Filter /Crypt).
crypt_method_t stream_crypt_method(const crypt_t &ctx, doc_t &doc,
                                   const parser::ast::dict_t &dict);

// Low-level primitives exposed for unit tests and synthetic encrypted PDF
// construction; not part of the high-level document API.
namespace crypto {

std::vector< uint8_t > md5(const uint8_t *data, std::size_t len);
std::vector< uint8_t > sha256(const uint8_t *data, std::size_t len);
std::vector< uint8_t > sha384(const uint8_t *data, std::size_t len);
std::vector< uint8_t > sha512(const uint8_t *data, std::size_t len);

std::vector< uint8_t > rc4(const uint8_t *key, std::size_t key_len,
                           const uint8_t *data, std::size_t len);

// AES-128/256 CBC without padding (len must be a multiple of 16).
std::vector< uint8_t > aes_cbc_encrypt_nopad(const uint8_t *key, std::size_t key_len,
                                             const uint8_t iv[16],
                                             const uint8_t *data, std::size_t len);
std::vector< uint8_t > aes_cbc_decrypt_nopad(const uint8_t *key, std::size_t key_len,
                                             const uint8_t iv[16],
                                             const uint8_t *data, std::size_t len);

// AES-128/256 CBC with prepended 16-byte IV and PKCS#7 padding (PDF format).
std::vector< uint8_t > aes_cbc_encrypt_pkcs7(const uint8_t *key, std::size_t key_len,
                                             const uint8_t iv[16],
                                             const uint8_t *data, std::size_t len);
std::vector< uint8_t > aes_cbc_decrypt_pkcs7(const uint8_t *key, std::size_t key_len,
                                             const uint8_t *data, std::size_t len);

// ISO 32000-2 §7.6.4.3.4 Algorithm 2.B hardened hash for R=6.
std::vector< uint8_t > compute_hash_r6(std::string_view pwd,
                                       const uint8_t salt[8],
                                       const uint8_t *udata, std::size_t ulen);

} // namespace crypto

} // namespace ypdf::model

#endif // YPDF_MODEL_CRYPT_HH
