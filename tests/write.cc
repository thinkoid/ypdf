// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE write

#include <ypdf/content/parse.hh>
#include <ypdf/model/acroform.hh>
#include <ypdf/model/crypt.hh>
#include <ypdf/model/doc.hh>
#include <ypdf/model/pages.hh>
#include <ypdf/write/form.hh>
#include <ypdf/write/serialize.hh>
#include <ypdf/write/writer.hh>

#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>
#include <boost/test/unit_test.hpp>

#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace ast    = ypdf::parser::ast;
namespace model  = ypdf::model;
namespace wr     = ypdf::write;
namespace crypto = ypdf::model::crypto;

namespace {

struct classic_pdf_t
{
    std::string buf = "%PDF-1.7\n";
    std::map< int, size_t > off;

    void add(int n, const std::string &body)
    {
        off[n] = buf.size();
        buf += std::to_string(n) + " 0 obj\n" + body + "\nendobj\n";
    }

    std::string finish(int size, int root)
    {
        const size_t xo = buf.size();
        buf += "xref\n0 " + std::to_string(size) + "\n";
        buf += "0000000000 65535 f \n";
        for (int n = 1; n < size; ++n) {
            char e[32];
            std::snprintf(e, sizeof e, "%010zu 00000 n \n", off[n]);
            buf += e;
        }
        buf += "trailer\n<< /Size " + std::to_string(size) + " /Root " +
               std::to_string(root) + " 0 R >>\nstartxref\n" +
               std::to_string(xo) + "\n%%EOF\n";
        return buf;
    }
};

std::string be16(size_t v)
{
    return { char((v >> 8) & 0xff), char(v & 0xff) };
}

std::string to_pdf_hex(const std::vector< uint8_t > &v)
{
    static const char *H = "0123456789abcdef";
    std::string out = "<";
    for (uint8_t b : v) {
        out.push_back(H[b >> 4]);
        out.push_back(H[b & 0xf]);
    }
    out.push_back('>');
    return out;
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

} // namespace

BOOST_AUTO_TEST_SUITE(write_suite)

// Canonical COS serializer -> re-parse round-trip identity across all AST types.
BOOST_AUTO_TEST_CASE(cos_serialize_roundtrip)
{
    ast::dict_t d;
    ast::value(d, "/Null")   = ast::obj_t(ast::null_t{});
    ast::value(d, "/BoolT")  = ast::obj_t(true);
    ast::value(d, "/BoolF")  = ast::obj_t(false);
    ast::value(d, "/Int")    = ast::obj_t(-42);
    ast::value(d, "/Real")   = ast::obj_t(0.000125);
    ast::value(d, "/NegZ")   = ast::obj_t(-0.0);
    ast::value(d, "/Ref")    = ast::obj_t(ast::ref_t{ 17, 2 });
    ast::value(d, "/Name")   = ast::obj_t(ast::name_t("/Name With #Space"));
    ast::value(d, "/Lit")    = ast::obj_t(wr::encode_literal_string("a(b)\\c\r\nd"));
    ast::value(d, "/Hex")    = ast::obj_t(wr::encode_hex_string(std::string_view("\x00\xfe\xff", 3)));
    ast::value(d, "/TxtUni") = ast::obj_t(wr::encode_text_string("Hello \xe2\x9c\x93"));
    ast::value(d, "/Arr")    = ast::obj_t(ast::array_t{ 1, 2.5, ast::name_t("/X") });

    const std::string wire = wr::serialize(ast::obj_t(d));
    // Reals must never use scientific notation (ISO 32000-1 §7.3.3).
    BOOST_TEST(wire.find("e-") == std::string::npos);
    BOOST_TEST(wire.find("E-") == std::string::npos);
    BOOST_TEST(wire.find("/Name#20With#20#23Space") != std::string::npos);

    const char *first = wire.data();
    const char *iter  = first;
    const char *last  = first + wire.size();
    ast::obj_t parsed;
    ypdf::parser::error_ctx_t err;
    BOOST_REQUIRE(ypdf::parser::obj(first, iter, last, parsed, err));

    const auto *pd = ast::get_if< ast::dict_t >(parsed);
    BOOST_REQUIRE(pd != nullptr);
    BOOST_TEST(ast::is< ast::null_t >(ast::at(*pd, "/Null")));
    BOOST_TEST(*ast::get_if< bool >(*pd, "/BoolT") == true);
    BOOST_TEST(*ast::get_if< bool >(*pd, "/BoolF") == false);
    BOOST_TEST(*ast::get_if< int >(*pd, "/Int") == -42);
    BOOST_TEST(*ast::get_if< double >(*pd, "/Real") == 0.000125);
    BOOST_TEST((*ast::get_if< ast::ref_t >(*pd, "/Ref") == ast::ref_t{ 17, 2 }));
    BOOST_TEST(*ast::get_if< ast::name_t >(*pd, "/Name") == "/Name With #Space");
    BOOST_TEST(ast::decode_string(*ast::get_if< ast::string_t >(*pd, "/Lit")) == "a(b)\\c\r\nd");
    BOOST_TEST(ast::decode_string(*ast::get_if< ast::string_t >(*pd, "/Hex")) ==
               std::string("\x00\xfe\xff", 3));
    BOOST_TEST(ast::decode_text_string(*ast::get_if< ast::string_t >(*pd, "/TxtUni")) ==
               "Hello \xe2\x9c\x93");
}

// Incremental update on a classic-xref PDF preserves original bytes verbatim,
// updates targeted objects, and reloads cleanly through ypdf::model::load().
BOOST_AUTO_TEST_CASE(incremental_classic_xref_and_form_fill)
{
    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R /Perms << /UR3 1 >> >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] "
             "/Contents 9 0 R /Annots [ 5 0 R 6 0 R 7 0 R 8 0 R ] >>");
    b.add(4, "<< /Fields [ 5 0 R 6 0 R 7 0 R 8 0 R ] /DA (/Helv 10 Tf 0 g) "
             "/NeedAppearances true /XFA (stub) >>");
    b.add(5, "<< /Subtype /Widget /FT /Tx /T (name) /Rect [ 72 700 272 716 ] /Q 0 >>");
    b.add(6, "<< /Subtype /Widget /FT /Tx /T (ssn) /Rect [ 72 670 180 686 ] "
             "/DA (/Cour 0 Tf 0 g) /Ff 16777216 /MaxLen 9 >>");
    b.add(7, "<< /Subtype /Widget /FT /Btn /T (single) /Rect [ 72 640 84 652 ] >>");
    b.add(8, "<< /Subtype /Widget /FT /Tx /T (amount) /Rect [ 300 700 400 716 ] /Q 2 >>");
    b.add(9, "<< /Length 22 >>\nstream\n0 0 612 792 re S\n     \nendstream");

    const std::string base = b.finish(10, 1);
    auto doc = model::load(base.data(), base.data() + base.size());
    BOOST_REQUIRE(bool(doc));

    wr::writer_t w(*doc);
    const std::unordered_map< std::string, std::string > vals = {
        { "name",   "Ada Lovelace" },
        { "ssn",    "123456789" },
        { "single", "true" },
        { "amount", "42,500" }
    };
    const size_t n = wr::fill_form(*doc, w, vals);
    BOOST_TEST(n == 4u);

    const std::string out = w.write();
    // Incremental update preserves original bytes untouched at the start.
    BOOST_REQUIRE(out.size() > base.size());
    BOOST_TEST(std::memcmp(out.data(), base.data(), base.size()) == 0);

    // Reload filled PDF cleanly through ypdf::model::load().
    auto doc2 = model::load(out.data(), out.data() + out.size());
    BOOST_REQUIRE(bool(doc2));

    const auto af2 = model::acroform(*doc2);
    BOOST_TEST(!af2.has_xfa);
    BOOST_TEST(!af2.has_perms);
    BOOST_TEST(!af2.need_appearances);
    BOOST_REQUIRE(af2.fields.size() == 4u);

    BOOST_TEST(af2.fields[0].value == "Ada Lovelace");
    BOOST_TEST(af2.fields[0].has_ap);
    BOOST_TEST(af2.fields[1].value == "123456789");
    BOOST_TEST(af2.fields[1].has_ap);
    BOOST_TEST(af2.fields[2].value == "/Yes");
    BOOST_TEST(af2.fields[2].as == "/Yes");
    BOOST_TEST(af2.fields[2].has_ap);
    BOOST_TEST(af2.fields[3].value == "42,500");
    BOOST_TEST(af2.fields[3].has_ap);

    // Verify synthesized /AP /N stream geometry and operators on text widget 5.
    const auto *ap = model::resolve_if< ast::dict_t >(*doc2, *af2.fields[0].dict, "/AP");
    BOOST_REQUIRE(ap != nullptr);
    const auto ap_sv = model::resolve_stream(*doc2, ast::at(*ap, "/N"));
    BOOST_REQUIRE(ap_sv.has_value());

    auto as_num = [](const ast::obj_t &o) -> double {
        if (const int *i = ast::get_if< int >(o))
            return double(*i);
        if (const double *d = ast::get_if< double >(o))
            return *d;
        return -1.0;
    };
    const auto *bbox = model::resolve_if< ast::array_t >(*doc2, *ap_sv->dict, "/BBox");
    BOOST_REQUIRE(bbox != nullptr && bbox->size() == 4u);
    BOOST_TEST(as_num((*bbox)[2]) == 200.0);
    BOOST_TEST(as_num((*bbox)[3]) == 16.0);

    const std::string ap_bytes(ap_sv->data->begin(), ap_sv->data->end());
    BOOST_TEST(ap_bytes.find("(Ada Lovelace) Tj") != std::string::npos);

    // Verify comb field 6 emits 9 positioned single-character Tj ops.
    const auto *ap6 = model::resolve_if< ast::dict_t >(*doc2, *af2.fields[1].dict, "/AP");
    BOOST_REQUIRE(ap6 != nullptr);
    const auto ap6_sv = model::resolve_stream(*doc2, ast::at(*ap6, "/N"));
    BOOST_REQUIRE(ap6_sv.has_value());
    std::vector< ypdf::content::op_t > ops6;
    BOOST_REQUIRE(ypdf::content::parse(ap6_sv->data->data(),
                                       ap6_sv->data->data() + ap6_sv->data->size(),
                                       ops6));
    int tj_count = 0;
    for (const auto &op : ops6) {
        if (op.op == "Tj")
            ++tj_count;
    }
    BOOST_TEST(tj_count == 9);

    // Untouched page content stream is preserved byte-for-byte.
    const auto ps2 = model::pages(*doc2);
    BOOST_REQUIRE(ps2.size() == 1u);
    const auto c2 = model::contents(*doc2, ps2[0]);
    BOOST_REQUIRE(c2.has_value());
    BOOST_TEST(*c2 == "0 0 612 792 re S\n     ");
}

// Incremental update on a PDF 1.5+ xref-stream + ObjStm base file must emit
// an incremental /Type /XRef stream per ISO 32000-1 §7.5.8.4.
BOOST_AUTO_TEST_CASE(incremental_xref_stream_base)
{
    const std::string o2 = "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>";
    const std::string o3 = "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Annots [ 4 0 R ] >>";
    const std::string o4 = "<< /Subtype /Widget /FT /Tx /T (box1) /Rect [ 50 700 200 715 ] >>";
    const std::string hdr = "2 0 3 " + std::to_string(o2.size() + 1) +
                            " 4 " + std::to_string(o2.size() + 1 + o3.size() + 1) + "\n";
    const std::string objstm_data = deflate_bytes(hdr + o2 + "\n" + o3 + "\n" + o4);

    std::string pdf = "%PDF-1.7\n";
    std::map< int, size_t > off;
    auto add = [&](int n, const std::string &body) {
        off[n] = pdf.size();
        pdf += std::to_string(n) + " 0 obj\n" + body + "\nendobj\n";
    };
    add(1, "<< /Type /ObjStm /Filter /FlateDecode /N 3 /First " +
           std::to_string(hdr.size()) + " /Length " +
           std::to_string(objstm_data.size()) + " >>\nstream\n" + objstm_data +
           "\nendstream");
    add(5, "<< /Type /Catalog /Pages 2 0 R /AcroForm 6 0 R >>");
    add(6, "<< /Fields [ 4 0 R ] >>");

    const size_t off7 = pdf.size();
    std::string xdata;
    xdata += std::string{ '\x00', '\x00', '\x00', '\x00' };
    xdata += '\x01' + be16(off[1]) + '\x00';
    xdata += '\x02' + be16(1)      + '\x00';
    xdata += '\x02' + be16(1)      + '\x01';
    xdata += '\x02' + be16(1)      + '\x02';
    xdata += '\x01' + be16(off[5]) + '\x00';
    xdata += '\x01' + be16(off[6]) + '\x00';
    xdata += '\x01' + be16(off7)   + '\x00';
    pdf += "7 0 obj\n<< /Type /XRef /Size 8 /W [ 1 2 1 ] /Root 5 0 R /Length " +
           std::to_string(xdata.size()) + " >>\nstream\n" + xdata +
           "\nendstream\nendobj\nstartxref\n" + std::to_string(off7) + "\n%%EOF\n";

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    wr::writer_t w(*doc);
    BOOST_TEST(wr::fill_form(*doc, w, { { "box1", "Updated From ObjStm" } }) == 1u);

    const std::string out = w.write();
    BOOST_TEST(std::memcmp(out.data(), pdf.data(), pdf.size()) == 0);
    // Appended section must use an xref stream (no classic "xref\n" appended).
    BOOST_TEST(out.find("\nxref\n", pdf.size()) == std::string::npos);

    auto doc2 = model::load(out.data(), out.data() + out.size());
    BOOST_REQUIRE(bool(doc2));
    const auto af2 = model::acroform(*doc2);
    BOOST_REQUIRE(af2.fields.size() == 1u);
    BOOST_TEST(af2.fields[0].value == "Updated From ObjStm");
    BOOST_TEST(af2.fields[0].has_ap);
    BOOST_TEST(af2.fields[0].page == 0);
}

// Encrypted AES-256 R=6 base form -> fill_form() -> write() emits a clean
// decrypted PDF that reloads without any encryption or password.
BOOST_AUTO_TEST_CASE(encrypted_aes256_base_rewrites_cleanly)
{
    std::vector< uint8_t > fk(32);
    for (int i = 0; i < 32; ++i)
        fk[i] = uint8_t(0x31 + i);
    const uint8_t u_vs[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    const uint8_t u_ks[8] = { 9, 10, 11, 12, 13, 14, 15, 16 };
    const uint8_t o_vs[8] = { 21, 22, 23, 24, 25, 26, 27, 28 };
    const uint8_t o_ks[8] = { 29, 30, 31, 32, 33, 34, 35, 36 };
    const uint8_t ziv[16] = {};

    auto u_val = crypto::compute_hash_r6("", u_vs, nullptr, 0);
    u_val.insert(u_val.end(), u_vs, u_vs + 8);
    u_val.insert(u_val.end(), u_ks, u_ks + 8);
    auto u_kenc = crypto::compute_hash_r6("", u_ks, nullptr, 0);
    auto ue_val = crypto::aes_cbc_encrypt_nopad(u_kenc.data(), 32, ziv, fk.data(), 32);

    auto o_val = crypto::compute_hash_r6("owner", o_vs, u_val.data(), 48);
    o_val.insert(o_val.end(), o_vs, o_vs + 8);
    o_val.insert(o_val.end(), o_ks, o_ks + 8);
    auto o_kenc = crypto::compute_hash_r6("owner", o_ks, u_val.data(), 48);
    auto oe_val = crypto::aes_cbc_encrypt_nopad(o_kenc.data(), 32, ziv, fk.data(), 32);

    auto enc256 = [&](const std::string &pt) {
        const uint8_t iv[16] = { 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20 };
        auto ct = crypto::aes_cbc_encrypt_pkcs7(
            fk.data(), 32, iv, reinterpret_cast< const uint8_t * >(pt.data()), pt.size());
        return std::string(reinterpret_cast< const char * >(ct.data()), ct.size());
    };

    const std::string fname_ct = enc256("y_d400wf_lname");
    const std::string da_ct    = enc256("/Helv 10 Tf 0 g");

    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Annots [ 5 0 R ] >>");
    b.add(4, "<< /Fields [ 5 0 R ] /DA " +
             to_pdf_hex(std::vector< uint8_t >(da_ct.begin(), da_ct.end())) + " >>");
    b.add(5, "<< /Subtype /Widget /FT /Tx /T " +
             to_pdf_hex(std::vector< uint8_t >(fname_ct.begin(), fname_ct.end())) +
             " /Rect [ 72 700 250 716 ] >>");
    b.add(6, "<< /Filter /Standard /V 5 /R 6 /Length 256 /P -1036"
             " /CF << /StdCF << /CFM /AESV3 /Length 32 /AuthEvent /DocOpen >> >>"
             " /StmF /StdCF /StrF /StdCF"
             " /O " + to_pdf_hex(o_val) + " /OE " + to_pdf_hex(oe_val) +
             " /U " + to_pdf_hex(u_val) + " /UE " + to_pdf_hex(ue_val) + " >>");

    // Append classic xref with /Encrypt 6 0 R.
    const size_t xo = b.buf.size();
    b.buf += "xref\n0 7\n0000000000 65535 f \n";
    for (int n = 1; n <= 6; ++n) {
        char e[32];
        std::snprintf(e, sizeof e, "%010zu 00000 n \n", b.off[n]);
        b.buf += e;
    }
    b.buf += "trailer\n<< /Size 7 /Root 1 0 R /Encrypt 6 0 R >>\nstartxref\n" +
             std::to_string(xo) + "\n%%EOF\n";

    auto doc = model::load(b.buf.data(), b.buf.data() + b.buf.size());
    BOOST_REQUIRE(bool(doc));
    BOOST_REQUIRE(doc->crypt.has_value());

    wr::writer_t w(*doc);
    BOOST_TEST(wr::fill_form(*doc, w, { { "y_d400wf_lname", "LEBOWSKI" } }) == 1u);

    const std::string out = w.write();

    // write_full() must emit a single contiguous 0 <Size> classic xref table
    // with linked free entries for skipped /Encrypt holes (ISO 32000-1 §7.5.4).
    const size_t xpos = out.rfind("\nxref\n");
    BOOST_REQUIRE(xpos != std::string::npos);
    const size_t tpos = out.find("\ntrailer\n", xpos);
    BOOST_REQUIRE(tpos != std::string::npos);
    const std::string xref_sec = out.substr(xpos + 1, tpos - xpos);
    BOOST_TEST(xref_sec.find("xref\n0 8\n") == 0u);
    // Object 6 was /Encrypt (skipped) -> entry 0 points to 6, entry 6 points to 0.
    BOOST_TEST(xref_sec.find("0000000006 65535 f \n") != std::string::npos);
    BOOST_TEST(xref_sec.find("0000000000 65535 f \n") != std::string::npos);
    // No sparse secondary subsection header (e.g. "7 1\n").
    BOOST_TEST(xref_sec.find("\n7 1\n") == std::string::npos);

    auto doc2 = model::load(out.data(), out.data() + out.size());
    BOOST_REQUIRE(bool(doc2));
    BOOST_TEST(!doc2->crypt.has_value()); // clean unencrypted rewrite

    const auto af2 = model::acroform(*doc2);
    BOOST_REQUIRE(af2.fields.size() == 1u);
    BOOST_TEST(af2.fields[0].name == "y_d400wf_lname");
    BOOST_TEST(af2.fields[0].value == "LEBOWSKI");
    BOOST_TEST(af2.fields[0].has_ap);
}

// Page content-stream stamping and form flattening (e.g. Form 8949 overflow).
BOOST_AUTO_TEST_CASE(stamp_page_and_flatten_form)
{
    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] "
             "/Contents 6 0 R /Annots [ 5 0 R ] >>");
    b.add(4, "<< /Fields [ 5 0 R ] /DA (/Helv 10 Tf 0 g) >>");
    b.add(5, "<< /Subtype /Widget /FT /Tx /T (lot_desc) /Rect [ 50 600 250 616 ] >>");
    // Base stream leaves an unbalanced translation CTM; stamp_page must isolate it.
    b.add(6, "<< /Length 22 >>\nstream\n1 0 0 1 100 100 cm\n   \nendstream");

    const std::string base = b.finish(7, 1);
    auto doc = model::load(base.data(), base.data() + base.size());
    BOOST_REQUIRE(bool(doc));

    wr::writer_t w(*doc);
    wr::fill_options_t opts;
    opts.flatten = true;
    BOOST_TEST(wr::fill_form(*doc, w, { { "lot_desc", "100 sh ACME" } }, opts) == 1u);

    // Also add an independent direct stamp (simulating an overflow row).
    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 1u);
    wr::stamp_t extra;
    extra.rect = { 50, 570, 250, 586 };
    extra.text = "200 sh GLOBEX";
    extra.font_size = 9.0;
    BOOST_TEST(wr::stamp_page(*doc, w, ps[0], { extra }));

    const std::string out = w.write();
    auto doc2 = model::load(out.data(), out.data() + out.size());
    BOOST_REQUIRE(bool(doc2));

    // Flattened widget removed from AcroForm & page /Annots.
    const auto af2 = model::acroform(*doc2);
    BOOST_TEST(af2.fields.empty());

    const auto ps2 = model::pages(*doc2);
    BOOST_REQUIRE(ps2.size() == 1u);
    const auto c2 = model::contents(*doc2, ps2[0]);
    BOOST_REQUIRE(c2.has_value());
    BOOST_TEST(c2->find("(100 sh ACME) Tj") != std::string::npos);
    BOOST_TEST(c2->find("(200 sh GLOBEX) Tj") != std::string::npos);
}

// /MK /CA button styles (e.g. NCDOR D-400 (l) filled disc) in stamp_page() and
// unembedded /ZapfDingbats /AP /N replacement vs. custom vector /AP preservation.
BOOST_AUTO_TEST_CASE(button_mk_ca_disc_and_zapf_ap_replacement)
{
    classic_pdf_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] "
             "/Annots [ 5 0 R 6 0 R ] >>");
    b.add(4, "<< /Fields [ 5 0 R 6 0 R ] >>");
    // Widget 5: NCDOR-style circle button with /MK /CA (l) and unembedded /ZaDb AP.
    b.add(5, "<< /Subtype /Widget /FT /Btn /T (circle_btn) "
             "/Rect [ 75 340 87 352 ] /AS /Off /MK << /CA (l) >> "
             "/AP << /N << /Yes 7 0 R >> >> >>");
    // Widget 6: custom vector AP (no /Font) must be preserved untouched.
    b.add(6, "<< /Subtype /Widget /FT /Btn /T (custom_btn) "
             "/Rect [ 100 340 112 352 ] /AS /Off "
             "/AP << /N << /Yes 9 0 R >> >> >>");
    const std::string zadb_s = "BT /ZaDb 12 Tf 0 g (l) Tj ET";
    b.add(7, "<< /Type /XObject /Subtype /Form /FormType 1 /BBox [ 0 0 12 12 ] "
             "/Resources << /Font << /ZaDb 8 0 R >> >> /Length " +
             std::to_string(zadb_s.size()) + " >>\nstream\n" + zadb_s + "\nendstream");
    b.add(8, "<< /Type /Font /Subtype /Type1 /BaseFont /ZapfDingbats >>");
    const std::string cust_s = "q 1 1 10 10 re f Q";
    b.add(9, "<< /Type /XObject /Subtype /Form /FormType 1 /BBox [ 0 0 12 12 ] "
             "/Length " + std::to_string(cust_s.size()) + " >>\nstream\n" +
             cust_s + "\nendstream");

    const std::string base = b.finish(10, 1);

    // 1. Non-flattened: replaces unembedded /ZaDb AP with vector filled disc,
    //    preserves custom vector AP untouched.
    {
        auto doc = model::load(base.data(), base.data() + base.size());
        BOOST_REQUIRE(bool(doc));
        const auto af0 = model::acroform(*doc);
        BOOST_REQUIRE(af0.fields.size() == 2u);
        BOOST_TEST(af0.fields[0].mk_ca == "l");
        BOOST_TEST(af0.fields[1].mk_ca.empty());

        wr::writer_t w(*doc);
        BOOST_TEST(wr::fill_form(*doc, w, {
            { "circle_btn", "true" },
            { "custom_btn", "true" }
        }) == 2u);
        const std::string out = w.write();

        auto doc2 = model::load(out.data(), out.data() + out.size());
        BOOST_REQUIRE(bool(doc2));
        const auto af2 = model::acroform(*doc2);
        BOOST_REQUIRE(af2.fields.size() == 2u);

        // circle_btn /AP /N /Yes is now a font-free Bézier filled disc (c + f).
        const auto *ap5 = model::resolve_if< ast::dict_t >(*doc2, *af2.fields[0].dict, "/AP");
        BOOST_REQUIRE(ap5 != nullptr);
        const auto *n5 = model::resolve_if< ast::dict_t >(*doc2, *ap5, "/N");
        BOOST_REQUIRE(n5 != nullptr);
        const auto sv5 = model::resolve_stream(*doc2, ast::at(*n5, "/Yes"));
        BOOST_REQUIRE(sv5.has_value());
        BOOST_TEST(ast::lookup(*sv5->dict, "/Resources") == nullptr);
        const std::string s5(sv5->data->begin(), sv5->data->end());
        BOOST_TEST(s5.find(" c\n") != std::string::npos);
        BOOST_TEST(s5.find("\nf\n") != std::string::npos);
        BOOST_TEST(s5.find("ZaDb") == std::string::npos);

        // custom_btn /AP /N /Yes kept its original custom vector stream.
        const auto *ap6 = model::resolve_if< ast::dict_t >(*doc2, *af2.fields[1].dict, "/AP");
        BOOST_REQUIRE(ap6 != nullptr);
        const auto *n6 = model::resolve_if< ast::dict_t >(*doc2, *ap6, "/N");
        BOOST_REQUIRE(n6 != nullptr);
        const auto sv6 = model::resolve_stream(*doc2, ast::at(*n6, "/Yes"));
        BOOST_REQUIRE(sv6.has_value());
        const std::string s6(sv6->data->begin(), sv6->data->end());
        BOOST_TEST(s6 == cust_s);
    }

    // 2. Flattened: circle_btn stamps a Bézier filled disc onto page /Contents.
    {
        auto doc = model::load(base.data(), base.data() + base.size());
        BOOST_REQUIRE(bool(doc));
        wr::writer_t w(*doc);
        wr::fill_options_t opts;
        opts.flatten = true;
        BOOST_TEST(wr::fill_form(*doc, w, { { "circle_btn", "true" } }, opts) == 1u);
        const std::string out = w.write();

        auto doc2 = model::load(out.data(), out.data() + out.size());
        BOOST_REQUIRE(bool(doc2));
        const auto ps2 = model::pages(*doc2);
        BOOST_REQUIRE(ps2.size() == 1u);
        const auto c2 = model::contents(*doc2, ps2[0]);
        BOOST_REQUIRE(c2.has_value());
        BOOST_TEST(c2->find(" c\n") != std::string::npos);
        BOOST_TEST(c2->find("\nf\n") != std::string::npos);
    }

    // 3. check_style_from_mk_ca mapping & cross/square synthesis.
    BOOST_TEST((wr::check_style_from_mk_ca("l") == wr::check_style_t::circle));
    BOOST_TEST((wr::check_style_from_mk_ca("8") == wr::check_style_t::cross));
    BOOST_TEST((wr::check_style_from_mk_ca("n") == wr::check_style_t::square));
    BOOST_TEST((wr::check_style_from_mk_ca("4") == wr::check_style_t::checkmark));
    BOOST_TEST((wr::check_style_from_mk_ca("") == wr::check_style_t::checkmark));

    auto [sq_d, sq_s] = wr::synthesize_check_ap({ 0, 0, 12, 12 }, true, wr::check_style_t::square);
    BOOST_TEST(sq_s.find(" re f\n") != std::string::npos);
    auto [cr_d, cr_s] = wr::synthesize_check_ap({ 0, 0, 12, 12 }, true, wr::check_style_t::cross);
    BOOST_TEST(cr_s.find(" l S\n") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
