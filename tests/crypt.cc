// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE crypt

#include <ypdf/model/crypt.hh>
#include <ypdf/model/doc.hh>
#include <ypdf/model/pages.hh>

#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>
#include <boost/test/unit_test.hpp>

#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace ast    = ypdf::parser::ast;
namespace model  = ypdf::model;
namespace crypto = ypdf::model::crypto;

namespace {

std::string to_hex(const std::vector< uint8_t > &v)
{
    static const char *H = "0123456789abcdef";
    std::string out;
    out.reserve(v.size() * 2);
    for (uint8_t b : v) {
        out.push_back(H[b >> 4]);
        out.push_back(H[b & 0xf]);
    }
    return out;
}

std::string pdf_hex(const std::vector< uint8_t > &v)
{
    return "<" + to_hex(v) + ">";
}

std::string pdf_hex(const std::string &s)
{
    std::vector< uint8_t > v(s.begin(), s.end());
    return pdf_hex(v);
}

std::string deflate_bytes(const std::string &in)
{
    std::ostringstream oss;
    boost::iostreams::filtering_ostream out;
    out.push(boost::iostreams::zlib_compressor());
    out.push(oss);
    out.write(in.data(), std::streamsize(in.size()));
    out.reset();
    return oss.str();
}

std::string be16(size_t v)
{
    return { char((v >> 8) & 0xff), char(v & 0xff) };
}

constexpr uint8_t kPad[32] = {
    0x28, 0xbf, 0x4e, 0x5e, 0x4e, 0x75, 0x8a, 0x41,
    0x64, 0x00, 0x4e, 0x56, 0xff, 0xfa, 0x01, 0x08,
    0x2e, 0x2e, 0x00, 0xb6, 0xd0, 0x68, 0x3e, 0x80,
    0x2f, 0x0c, 0xa9, 0xfe, 0x64, 0x53, 0x69, 0x7a
};

std::array< uint8_t, 32 > pad_pwd(std::string_view p)
{
    std::array< uint8_t, 32 > out;
    const size_t n = std::min< size_t >(p.size(), 32);
    for (size_t i = 0; i < n; ++i)
        out[i] = uint8_t(p[i]);
    if (n < 32)
        std::memcpy(out.data() + n, kPad, 32 - n);
    return out;
}

struct r24_params_t
{
    std::vector< uint8_t > o_val;
    std::vector< uint8_t > u_val;
    std::vector< uint8_t > file_key;
};

r24_params_t make_r24(std::string_view user_pwd, std::string_view owner_pwd,
                      int32_t perms, const std::string &id0,
                      int key_len, int r, bool encrypt_metadata)
{
    const auto op = pad_pwd(owner_pwd.empty() ? user_pwd : owner_pwd);
    auto oh = crypto::md5(op.data(), op.size());
    if (r >= 3) {
        for (int i = 0; i < 50; ++i)
            oh = crypto::md5(oh.data(), oh.size());
    }
    oh.resize(size_t(key_len));

    const auto up = pad_pwd(user_pwd);
    std::vector< uint8_t > o_val(up.begin(), up.end());
    if (r == 2) {
        o_val = crypto::rc4(oh.data(), oh.size(), o_val.data(), o_val.size());
    } else {
        std::vector< uint8_t > tk(oh.size());
        for (int i = 0; i < 20; ++i) {
            for (size_t j = 0; j < oh.size(); ++j)
                tk[j] = oh[j] ^ uint8_t(i);
            o_val = crypto::rc4(tk.data(), tk.size(), o_val.data(), o_val.size());
        }
    }

    // File key (Algorithm 2)
    std::vector< uint8_t > buf(up.begin(), up.end());
    buf.insert(buf.end(), o_val.begin(), o_val.end());
    const uint32_t pu = uint32_t(perms);
    buf.push_back(uint8_t(pu & 0xff));
    buf.push_back(uint8_t((pu >> 8) & 0xff));
    buf.push_back(uint8_t((pu >> 16) & 0xff));
    buf.push_back(uint8_t((pu >> 24) & 0xff));
    buf.insert(buf.end(), id0.begin(), id0.end());
    if (r >= 4 && !encrypt_metadata) {
        buf.insert(buf.end(), { 0xff, 0xff, 0xff, 0xff });
    }
    auto fk = crypto::md5(buf.data(), buf.size());
    if (r >= 3) {
        for (int i = 0; i < 50; ++i)
            fk = crypto::md5(fk.data(), size_t(key_len));
    }
    fk.resize(size_t(key_len));

    // U value (Algorithm 4/5)
    std::vector< uint8_t > u_val;
    if (r == 2) {
        u_val = crypto::rc4(fk.data(), fk.size(), kPad, 32);
    } else {
        std::vector< uint8_t > seed(kPad, kPad + 32);
        seed.insert(seed.end(), id0.begin(), id0.end());
        auto uh = crypto::md5(seed.data(), seed.size());
        auto u16 = crypto::rc4(fk.data(), fk.size(), uh.data(), uh.size());
        std::vector< uint8_t > tk(fk.size());
        for (int i = 1; i <= 19; ++i) {
            for (size_t j = 0; j < fk.size(); ++j)
                tk[j] = fk[j] ^ uint8_t(i);
            u16 = crypto::rc4(tk.data(), tk.size(), u16.data(), u16.size());
        }
        u_val = u16;
        u_val.resize(32, 0x00);
    }

    return { o_val, u_val, fk };
}

std::vector< uint8_t > obj_key_r24(const std::vector< uint8_t > &fk,
                                   int num, int gen, bool is_aes)
{
    std::vector< uint8_t > buf = fk;
    buf.push_back(uint8_t(num & 0xff));
    buf.push_back(uint8_t((num >> 8) & 0xff));
    buf.push_back(uint8_t((num >> 16) & 0xff));
    buf.push_back(uint8_t(gen & 0xff));
    buf.push_back(uint8_t((gen >> 8) & 0xff));
    if (is_aes)
        buf.insert(buf.end(), { 's', 'A', 'l', 'T' });
    auto h = crypto::md5(buf.data(), buf.size());
    h.resize(std::min< size_t >(fk.size() + 5, 16));
    return h;
}

std::string enc_rc4(const std::vector< uint8_t > &fk, int num, int gen,
                    const std::string &pt)
{
    const auto k = obj_key_r24(fk, num, gen, false);
    const auto ct = crypto::rc4(k.data(), k.size(),
                                reinterpret_cast< const uint8_t * >(pt.data()),
                                pt.size());
    return std::string(reinterpret_cast< const char * >(ct.data()), ct.size());
}

std::string enc_aes128(const std::vector< uint8_t > &fk, int num, int gen,
                       const std::string &pt)
{
    const auto k = obj_key_r24(fk, num, gen, true);
    const uint8_t iv[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    const auto ct = crypto::aes_cbc_encrypt_pkcs7(
        k.data(), k.size(), iv,
        reinterpret_cast< const uint8_t * >(pt.data()), pt.size());
    return std::string(reinterpret_cast< const char * >(ct.data()), ct.size());
}

std::string enc_aes256(const std::vector< uint8_t > &fk, const std::string &pt)
{
    const uint8_t iv[16] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
                             0x90, 0xa0, 0xb0, 0xc0, 0xd0, 0xe0, 0xf0, 0x01 };
    const auto ct = crypto::aes_cbc_encrypt_pkcs7(
        fk.data(), fk.size(), iv,
        reinterpret_cast< const uint8_t * >(pt.data()), pt.size());
    return std::string(reinterpret_cast< const char * >(ct.data()), ct.size());
}

struct r6_params_t
{
    std::vector< uint8_t > u_val;
    std::vector< uint8_t > ue_val;
    std::vector< uint8_t > o_val;
    std::vector< uint8_t > oe_val;
    std::vector< uint8_t > file_key;
};

r6_params_t make_r6(std::string_view user_pwd, std::string_view owner_pwd)
{
    std::vector< uint8_t > fk(32);
    for (int i = 0; i < 32; ++i)
        fk[i] = uint8_t(0xa0 + i);

    const uint8_t u_vsalt[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const uint8_t u_ksalt[8] = { 9, 10, 11, 12, 13, 14, 15, 16 };
    const uint8_t o_vsalt[8] = { 21, 22, 23, 24, 25, 26, 27, 28 };
    const uint8_t o_ksalt[8] = { 29, 30, 31, 32, 33, 34, 35, 36 };
    const uint8_t zero_iv[16] = {};

    auto u_hash = crypto::compute_hash_r6(user_pwd, u_vsalt, nullptr, 0);
    std::vector< uint8_t > u_val = u_hash;
    u_val.insert(u_val.end(), u_vsalt, u_vsalt + 8);
    u_val.insert(u_val.end(), u_ksalt, u_ksalt + 8);

    auto u_kenc = crypto::compute_hash_r6(user_pwd, u_ksalt, nullptr, 0);
    auto ue_val = crypto::aes_cbc_encrypt_nopad(u_kenc.data(), 32, zero_iv,
                                                fk.data(), 32);

    auto o_hash = crypto::compute_hash_r6(owner_pwd, o_vsalt, u_val.data(), 48);
    std::vector< uint8_t > o_val = o_hash;
    o_val.insert(o_val.end(), o_vsalt, o_vsalt + 8);
    o_val.insert(o_val.end(), o_ksalt, o_ksalt + 8);

    auto o_kenc = crypto::compute_hash_r6(owner_pwd, o_ksalt, u_val.data(), 48);
    auto oe_val = crypto::aes_cbc_encrypt_nopad(o_kenc.data(), 32, zero_iv,
                                                fk.data(), 32);

    return { u_val, ue_val, o_val, oe_val, fk };
}

struct classic_pdf_t
{
    std::string buf = "%PDF-1.7\n";
    std::map< int, size_t > off;

    void add(int n, const std::string &body)
    {
        off[n] = buf.size();
        buf += std::to_string(n) + " 0 obj\n" + body + "\nendobj\n";
    }

    std::string finish(int size, const std::string &trailer_entries)
    {
        const size_t xo = buf.size();
        buf += "xref\n0 " + std::to_string(size) + "\n";
        buf += "0000000000 65535 f \n";
        for (int n = 1; n < size; ++n) {
            char e[32];
            std::snprintf(e, sizeof e, "%010zu 00000 n \n", off[n]);
            buf += e;
        }
        buf += "trailer\n<< /Size " + std::to_string(size) + " " +
               trailer_entries + " >>\nstartxref\n" + std::to_string(xo) +
               "\n%%EOF\n";
        return buf;
    }
};

} // namespace

BOOST_AUTO_TEST_SUITE(crypt_suite)

// Verify MD5, SHA-256, SHA-384, SHA-512, RC4, and AES-128/256 against
// standard RFC 1321 / FIPS 180-4 / FIPS 197 test vectors.
BOOST_AUTO_TEST_CASE(primitives_test_vectors)
{
    const auto *abc = reinterpret_cast< const uint8_t * >("abc");

    BOOST_TEST(to_hex(crypto::md5(abc, 3)) ==
               "900150983cd24fb0d6963f7d28e17f72");
    BOOST_TEST(to_hex(crypto::sha256(abc, 3)) ==
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    BOOST_TEST(to_hex(crypto::sha384(abc, 3)) ==
               "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
               "8086072ba1e7cc2358baeca134c825a7");
    BOOST_TEST(to_hex(crypto::sha512(abc, 3)) ==
               "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
               "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");

    // RFC 6229 / Wikipedia RC4 vector: Key="Key", Plaintext="Plaintext"
    const auto rc4_ct = crypto::rc4(
        reinterpret_cast< const uint8_t * >("Key"), 3,
        reinterpret_cast< const uint8_t * >("Plaintext"), 9);
    BOOST_TEST(to_hex(rc4_ct) == "bbf316e8d940af0ad3");

    // FIPS 197 Appendix C.1 (AES-128) & C.3 (AES-256) via zero-IV single-block CBC
    const uint8_t pt[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
    };
    const uint8_t zero_iv[16] = {};

    const uint8_t k128[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
    };
    const auto ct128 = crypto::aes_cbc_encrypt_nopad(k128, 16, zero_iv, pt, 16);
    BOOST_TEST(to_hex(ct128) == "69c4e0d86a7b0430d8cdb78070b4c55a");
    const auto rt128 = crypto::aes_cbc_decrypt_nopad(k128, 16, zero_iv, ct128.data(), 16);
    BOOST_TEST(std::memcmp(rt128.data(), pt, 16) == 0);

    const uint8_t k256[32] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f
    };
    const auto ct256 = crypto::aes_cbc_encrypt_nopad(k256, 32, zero_iv, pt, 16);
    BOOST_TEST(to_hex(ct256) == "8ea2b7ca516745bfeafc49904b496089");
    const auto rt256 = crypto::aes_cbc_decrypt_nopad(k256, 32, zero_iv, ct256.data(), 16);
    BOOST_TEST(std::memcmp(rt256.data(), pt, 16) == 0);
}

// RC4-40 (V=1, R=2), empty user password.
BOOST_AUTO_TEST_CASE(rc4_40_r2_empty_password)
{
    const std::string id0 = "0123456789abcdef";
    const int32_t perms = -4;
    const auto p = make_r24("", "owner1", perms, id0, 5, 2, true);

    const std::string title_pt = "RC4-40 Title";
    const std::string stm_pt   = "BT /F1 12 Tf (Hello RC4-40) Tj ET";

    const std::string title_ct = enc_rc4(p.file_key, 4, 0, title_pt);
    const std::string stm_ct   = enc_rc4(p.file_key, 3, 0, stm_pt);

    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 5 0 R ] >>");
    b.add(3, "<< /Length " + std::to_string(stm_ct.size()) + " >>\nstream\n" +
             stm_ct + "\nendstream");
    b.add(4, "<< /Title " + pdf_hex(title_ct) + " >>");
    b.add(5, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Contents 3 0 R >>");
    b.add(6, "<< /Filter /Standard /V 1 /R 2 /Length 40 /P " + std::to_string(perms) +
             " /O " + pdf_hex(p.o_val) + " /U " + pdf_hex(p.u_val) + " >>");

    const std::string pdf = b.finish(
        7, "/Root 1 0 R /Info 4 0 R /Encrypt 6 0 R /ID [ " +
           pdf_hex(id0) + " " + pdf_hex(id0) + " ]");

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));
    BOOST_REQUIRE(doc->crypt.has_value());
    BOOST_TEST(doc->crypt->v == 1);
    BOOST_TEST(doc->crypt->r == 2);

    const auto *info = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Info");
    BOOST_REQUIRE(info != nullptr);
    const auto *t = ast::get_if< ast::string_t >(*info, "/Title");
    BOOST_REQUIRE(t != nullptr);
    BOOST_TEST(ast::decode_string(*t) == title_pt);

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 1u);
    const auto c = model::contents(*doc, ps[0]);
    BOOST_REQUIRE(c.has_value());
    BOOST_TEST(*c == stm_pt);

    // Wrong password rejected.
    BOOST_TEST(!model::load(pdf.data(), pdf.data() + pdf.size(), "wrong").has_value());
    // Owner password accepted.
    BOOST_TEST(model::load(pdf.data(), pdf.data() + pdf.size(), "owner1").has_value());
}

// RC4-128 (V=2, R=3) with non-empty user password + owner password.
BOOST_AUTO_TEST_CASE(rc4_128_r3_passwords)
{
    const std::string id0 = "fedcba9876543210";
    const int32_t perms = -3904;
    const auto p = make_r24("secret-user", "secret-owner", perms, id0, 16, 3, true);

    const std::string msg_pt = "Confidential (RC4-128)";
    const std::string msg_ct = enc_rc4(p.file_key, 2, 0, msg_pt);

    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog >>");
    b.add(2, "<< /Subject " + pdf_hex(msg_ct) + " >>");
    b.add(3, "<< /Filter /Standard /V 2 /R 3 /Length 128 /P " + std::to_string(perms) +
             " /O " + pdf_hex(p.o_val) + " /U " + pdf_hex(p.u_val) + " >>");

    const std::string pdf = b.finish(
        4, "/Root 1 0 R /Info 2 0 R /Encrypt 3 0 R /ID [ " +
           pdf_hex(id0) + " " + pdf_hex(id0) + " ]");

    BOOST_TEST(!model::load(pdf.data(), pdf.data() + pdf.size()).has_value());
    BOOST_TEST(!model::load(pdf.data(), pdf.data() + pdf.size(), "wrong").has_value());

    for (const char *pw : { "secret-user", "secret-owner" }) {
        auto doc = model::load(pdf.data(), pdf.data() + pdf.size(), pw);
        BOOST_REQUIRE(bool(doc));
        const auto *info = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Info");
        BOOST_REQUIRE(info != nullptr);
        const auto *s = ast::get_if< ast::string_t >(*info, "/Subject");
        BOOST_REQUIRE(s != nullptr);
        BOOST_TEST(ast::decode_string(*s) == msg_pt);
    }
}

// AES-128 (V=4, R=4) with /EncryptMetadata false and /Filter /Crypt /Identity.
BOOST_AUTO_TEST_CASE(aes128_r4_metadata_and_crypt_filter)
{
    const std::string id0 = "aes128-doc-id-00";
    const int32_t perms = -1036;
    const auto p = make_r24("", "owner4", perms, id0, 16, 4, false);

    const std::string title_pt = "AES-128 Form";
    const std::string stm_pt   = "q 1 0 0 1 0 0 cm Q";
    const std::string meta_pt  = "<x:xmpmeta>plain metadata</x:xmpmeta>";
    const std::string id_stm   = "unencrypted-via-identity-cf";

    const std::string title_ct = enc_aes128(p.file_key, 4, 0, title_pt);
    const std::string stm_ct   = enc_aes128(p.file_key, 3, 0, deflate_bytes(stm_pt));

    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /Metadata 6 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 5 0 R ] >>");
    b.add(3, "<< /Filter /FlateDecode /Length " + std::to_string(stm_ct.size()) +
             " >>\nstream\n" + stm_ct + "\nendstream");
    b.add(4, "<< /Title " + pdf_hex(title_ct) + " >>");
    b.add(5, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Contents 3 0 R >>");
    b.add(6, "<< /Type /Metadata /Subtype /XML /Length " + std::to_string(meta_pt.size()) +
             " >>\nstream\n" + meta_pt + "\nendstream");
    b.add(7, "<< /Filter /Crypt /DecodeParms << /Name /Identity >> /Length " +
             std::to_string(id_stm.size()) + " >>\nstream\n" + id_stm + "\nendstream");
    b.add(8, "<< /Filter /Standard /V 4 /R 4 /Length 128 /P " + std::to_string(perms) +
             " /EncryptMetadata false"
             " /CF << /StdCF << /CFM /AESV2 /Length 16 /AuthEvent /DocOpen >> >>"
             " /StmF /StdCF /StrF /StdCF"
             " /O " + pdf_hex(p.o_val) + " /U " + pdf_hex(p.u_val) + " >>");

    const std::string pdf = b.finish(
        9, "/Root 1 0 R /Info 4 0 R /Encrypt 8 0 R /ID [ " +
           pdf_hex(id0) + " " + pdf_hex(id0) + " ]");

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));
    BOOST_REQUIRE(doc->crypt.has_value());
    BOOST_TEST(!doc->crypt->encrypt_metadata);

    const auto *info = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Info");
    BOOST_REQUIRE(info != nullptr);
    BOOST_TEST(ast::decode_string(*ast::get_if< ast::string_t >(*info, "/Title")) == title_pt);

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 1u);
    const auto c = model::contents(*doc, ps[0]);
    BOOST_REQUIRE(c.has_value());
    BOOST_TEST(*c == stm_pt);

    // Unencrypted /Type /Metadata stream stays intact.
    const auto meta = model::resolve_stream(*doc, ast::ref_t{ 6, 0 });
    BOOST_REQUIRE(meta.has_value());
    BOOST_TEST(std::string(meta->data->begin(), meta->data->end()) == meta_pt);

    // /Filter /Crypt /Name /Identity stream stays intact and decodes cleanly.
    const auto idv = model::resolve_stream(*doc, ast::ref_t{ 7, 0 });
    BOOST_REQUIRE(idv.has_value());
    BOOST_TEST(std::string(idv->data->begin(), idv->data->end()) == id_stm);
    auto dec7 = ypdf::stream::decode(
        *idv->dict, std::string(idv->data->begin(), idv->data->end()));
    BOOST_REQUIRE(dec7.has_value());
    BOOST_TEST(*dec7 == id_stm);
}

// AES-256 (V=5, R=6, ISO 32000-2 Algorithm 2.A/2.B) with empty user password,
// owner permissions lock P=-1036, encrypted ObjStm (FlateDecode), and xref stream
// -- mirroring real-world NCDOR D-400 government forms.
BOOST_AUTO_TEST_CASE(aes256_r6_encrypted_objstm_and_passwords)
{
    const auto p = make_r6("", "ncdor-owner-lock");

    // Pack objects 2 (/Pages) and 3 (/Page) inside ObjStm 1 (plaintext inside ObjStm,
    // then FlateDecode compressed, then AES-256 encrypted as a whole stream).
    const std::string o2 = "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>";
    const std::string o3 = "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] "
                           "/Contents 4 0 R /Resources << /Font << /F1 << /Type /Font "
                           "/Subtype /Type1 /BaseFont /Helvetica >> >> >> >>";
    const std::string hdr = "2 0 3 " + std::to_string(o2.size() + 1) + "\n";
    const std::string objstm_plain = hdr + o2 + "\n" + o3;
    const std::string objstm_ct = enc_aes256(p.file_key, deflate_bytes(objstm_plain));

    const std::string content_plain = "BT /F1 12 Tf 72 720 Td (NC D-400 AES-256) Tj ET";
    const std::string content_ct = enc_aes256(p.file_key, deflate_bytes(content_plain));

    const std::string info_title_ct = enc_aes256(p.file_key, "2025 Form D-400");

    std::string pdf = "%PDF-1.7\n";
    std::map< int, size_t > off;
    auto add = [&](int n, const std::string &body) {
        off[n] = pdf.size();
        pdf += std::to_string(n) + " 0 obj\n" + body + "\nendobj\n";
    };

    add(1, "<< /Type /ObjStm /Filter /FlateDecode /N 2 /First " +
           std::to_string(hdr.size()) + " /Length " +
           std::to_string(objstm_ct.size()) + " >>\nstream\n" + objstm_ct +
           "\nendstream");
    add(4, "<< /Filter /FlateDecode /Length " + std::to_string(content_ct.size()) +
           " >>\nstream\n" + content_ct + "\nendstream");
    add(5, "<< /Type /Catalog /Pages 2 0 R >>");
    add(6, "<< /Title " + pdf_hex(info_title_ct) + " >>");
    add(7, "<< /Filter /Standard /V 5 /R 6 /Length 256 /P -1036"
           " /CF << /StdCF << /CFM /AESV3 /Length 32 /AuthEvent /DocOpen >> >>"
           " /StmF /StdCF /StrF /StdCF"
           " /O " + pdf_hex(p.o_val) + " /OE " + pdf_hex(p.oe_val) +
           " /U " + pdf_hex(p.u_val) + " /UE " + pdf_hex(p.ue_val) + " >>");

    // Unencrypted XRef stream (object 8)
    const size_t off8 = pdf.size();
    std::string xdata;
    xdata += std::string{ '\x00', '\x00', '\x00', '\x00' }; // 0: free
    xdata += '\x01' + be16(off[1]) + '\x00';                // 1: ObjStm
    xdata += '\x02' + be16(1)      + '\x00';                // 2: in ObjStm 1, idx 0
    xdata += '\x02' + be16(1)      + '\x01';                // 3: in ObjStm 1, idx 1
    xdata += '\x01' + be16(off[4]) + '\x00';                // 4: Contents
    xdata += '\x01' + be16(off[5]) + '\x00';                // 5: Catalog
    xdata += '\x01' + be16(off[6]) + '\x00';                // 6: Info
    xdata += '\x01' + be16(off[7]) + '\x00';                // 7: Encrypt
    xdata += '\x01' + be16(off8)   + '\x00';                // 8: XRef

    pdf += "8 0 obj\n<< /Type /XRef /Size 9 /W [ 1 2 1 ] /Root 5 0 R /Info 6 0 R "
           "/Encrypt 7 0 R /Length " + std::to_string(xdata.size()) +
           " >>\nstream\n" + xdata + "\nendstream\nendobj\nstartxref\n" +
           std::to_string(off8) + "\n%%EOF\n";

    // Default empty password succeeds.
    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));
    BOOST_REQUIRE(doc->crypt.has_value());
    BOOST_TEST(doc->crypt->v == 5);
    BOOST_TEST(doc->crypt->r == 6);
    BOOST_TEST(doc->crypt->permissions == -1036);

    const auto *info = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Info");
    BOOST_REQUIRE(info != nullptr);
    const auto *title = ast::get_if< ast::string_t >(*info, "/Title");
    BOOST_REQUIRE(title != nullptr);
    BOOST_TEST(ast::decode_string(*title) == "2025 Form D-400");

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 1u);
    const auto content = model::contents(*doc, ps[0]);
    BOOST_REQUIRE(content.has_value());
    BOOST_TEST(*content == content_plain);

    // Owner password also authenticates; wrong password fails.
    BOOST_TEST(model::load(pdf.data(), pdf.data() + pdf.size(), "ncdor-owner-lock").has_value());
    BOOST_TEST(!model::load(pdf.data(), pdf.data() + pdf.size(), "wrong-pass").has_value());
}

// AES-256 (V=5, R=6) with non-empty user password.
BOOST_AUTO_TEST_CASE(aes256_r6_non_empty_user_password)
{
    const auto p = make_r6("user-pass-2025", "owner-pass-2025");
    const std::string secret = "Taxpayer Secret String";
    const std::string secret_ct = enc_aes256(p.file_key, secret);

    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog >>");
    b.add(2, "<< /Note " + pdf_hex(secret_ct) + " >>");
    b.add(3, "<< /Filter /Standard /V 5 /R 6 /Length 256 /P -1036"
             " /CF << /StdCF << /CFM /AESV3 /Length 32 /AuthEvent /DocOpen >> >>"
             " /StmF /StdCF /StrF /StdCF"
             " /O " + pdf_hex(p.o_val) + " /OE " + pdf_hex(p.oe_val) +
             " /U " + pdf_hex(p.u_val) + " /UE " + pdf_hex(p.ue_val) + " >>");
    const std::string pdf = b.finish(4, "/Root 1 0 R /Info 2 0 R /Encrypt 3 0 R");

    BOOST_TEST(!model::load(pdf.data(), pdf.data() + pdf.size()).has_value());
    BOOST_TEST(!model::load(pdf.data(), pdf.data() + pdf.size(), "nope").has_value());

    for (const char *pw : { "user-pass-2025", "owner-pass-2025" }) {
        auto doc = model::load(pdf.data(), pdf.data() + pdf.size(), pw);
        BOOST_REQUIRE(bool(doc));
        const auto *info = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Info");
        BOOST_REQUIRE(info != nullptr);
        BOOST_TEST(ast::decode_string(*ast::get_if< ast::string_t >(*info, "/Note")) == secret);
    }
}

BOOST_AUTO_TEST_SUITE_END()
