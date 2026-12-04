// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE stream

#include <cstdint>
#include <optional>
#include <string>

#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <ypdf/stream/decode.hh>
#include <ypdf/parser/ast/xref.hh>

namespace ast = ypdf::parser::ast;

BOOST_AUTO_TEST_SUITE(decode)

static ast::obj_t name(const char *s) { return ast::obj_t(ast::name_t(s)); }

static ast::dict_t with_filter(const char *filter)
{
    ast::dict_t d;
    d.emplace_back("/Filter", name(filter));
    return d;
}

static std::string zlib(const std::string &in)
{
    io::filtering_istream s;
    s.push(io::zlib_compressor());
    s.push(io::array_source(in.data(), in.size()));
    return std::string(std::istreambuf_iterator< char >(s),
                       std::istreambuf_iterator< char >());
}

// A dict with no /Filter returns the raw bytes unchanged.
BOOST_AUTO_TEST_CASE(no_filter_passthrough)
{
    ast::dict_t d;
    auto out = ypdf::stream::decode(d, "hello");
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == std::string("hello"));
}

// Single named filter.
BOOST_AUTO_TEST_CASE(asciihex_by_name)
{
    auto out = ypdf::stream::decode(with_filter("/ASCIIHexDecode"), "4142>");
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == std::string("AB"));
}

// Inline-image abbreviation.
BOOST_AUTO_TEST_CASE(asciihex_by_abbreviation)
{
    auto out = ypdf::stream::decode(with_filter("/AHx"), "4142>");
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == std::string("AB"));
}

// Unknown filter -> nullopt so the caller can skip.
BOOST_AUTO_TEST_CASE(unknown_filter)
{
    auto out = ypdf::stream::decode(with_filter("/NoSuchDecode"), "data");
    BOOST_TEST(!out.has_value());
}

// Multi-filter chain: /Filter [/ASCIIHexDecode /RunLengthDecode] decodes the hex
// first, then run-length -- exercising the reverse push order.
BOOST_AUTO_TEST_CASE(make_filter_chain_order)
{
    ast::dict_t d;
    ast::array_t fs;
    fs.push_back(name("/ASCIIHexDecode"));
    fs.push_back(name("/RunLengthDecode"));
    d.emplace_back("/Filter", ast::obj_t(fs));

    // hex of {01 41 42 80}: a literal run of "AB" followed by the EOD marker.
    auto out = ypdf::stream::decode(d, "01414280>");
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == std::string("AB"));
}

// FlateDecode via boost's zlib.
BOOST_AUTO_TEST_CASE(flate)
{
    const std::string payload = "the quick brown fox";
    auto out = ypdf::stream::decode(with_filter("/FlateDecode"), zlib(payload));
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == payload);
}

// An indirect /DecodeParms value resolves through the caller's hook: the
// flate_tiff_predictor stream again, but /Columns supplied as "7 0 R".
BOOST_AUTO_TEST_CASE(indirect_parm_value)
{
    ast::sequence_t body;
    body.emplace_back(ast::obj_t(4));

    const ast::iobj_t four{ ast::xref_t(ast::basic_xref_t{ { 7, 0 }, 0 }),
                            std::move(body) };

    ast::dict_t parms;
    parms.emplace_back("/Predictor", ast::obj_t(2));
    parms.emplace_back("/Columns", ast::obj_t(ast::ref_t{ 7, 0 }));
    parms.emplace_back("/Colors", ast::obj_t(1));
    parms.emplace_back("/BitsPerComponent", ast::obj_t(8));

    ast::dict_t d;
    d.emplace_back("/Filter", name("/FlateDecode"));
    d.emplace_back("/DecodeParms", ast::obj_t(parms));

    const std::string encoded = std::string("\x0a\x0a\x0a\xfb", 4);
    const std::string expected = std::string("\x0a\x14\x1e\x19", 4);

    auto out = ypdf::stream::decode(d, zlib(encoded), [&](const ast::ref_t &r) {
        return r.num == 7 ? &four : nullptr;
    });
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == expected);
}

// FlateDecode + TIFF Predictor 2: the predictor stage must decode after flate.
BOOST_AUTO_TEST_CASE(flate_tiff_predictor)
{
    // 4 samples, 8-bit, 1 component: deltas 10,10,10,-5 -> 10,20,30,25.
    const std::string encoded = std::string("\x0a\x0a\x0a\xfb", 4);
    const std::string expected = std::string("\x0a\x14\x1e\x19", 4);

    ast::dict_t parms;
    parms.emplace_back("/Predictor", ast::obj_t(2));
    parms.emplace_back("/Columns", ast::obj_t(4));
    parms.emplace_back("/Colors", ast::obj_t(1));
    parms.emplace_back("/BitsPerComponent", ast::obj_t(8));

    ast::dict_t d;
    d.emplace_back("/Filter", name("/FlateDecode"));
    d.emplace_back("/DecodeParms", ast::obj_t(parms));

    auto out = ypdf::stream::decode(d, zlib(encoded));
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == expected);
}

// PNG Paeth predictor (tag 4) over two rows, exercising upper-left (c) and
// 16-bpc support.
BOOST_AUTO_TEST_CASE(flate_png_paeth_and_16bpc)
{
    // 2 columns, 1 color, 16 bpc -> Bpp = 2, 4 payload bytes/row.
    // Row 0 (None, tag 0):  10, 20, 30, 40
    // Row 1 (Paeth, tag 4): target 15, 25, 35, 45
    //   i=0: a=0,  b=10, c=0  -> Paeth=10 -> delta=5
    //   i=1: a=0,  b=20, c=0  -> Paeth=20 -> delta=5
    //   i=2: a=15, b=30, c=10 -> p=35, pa=20, pb=5, pc=25 -> Paeth=30 -> delta=5
    //   i=3: a=25, b=40, c=20 -> p=45, pa=20, pb=5, pc=25 -> Paeth=40 -> delta=5
    const std::string encoded(
        "\x00\x0a\x14\x1e\x28"
        "\x04\x05\x05\x05\x05", 10);
    const std::string expected(
        "\x0a\x14\x1e\x28"
        "\x0f\x19\x23\x2d", 8);

    ast::dict_t parms;
    parms.emplace_back("/Predictor", ast::obj_t(15));
    parms.emplace_back("/Columns", ast::obj_t(2));
    parms.emplace_back("/Colors", ast::obj_t(1));
    parms.emplace_back("/BitsPerComponent", ast::obj_t(16));

    ast::dict_t d;
    d.emplace_back("/Filter", name("/FlateDecode"));
    d.emplace_back("/DecodeParms", ast::obj_t(parms));

    auto out = ypdf::stream::decode(d, zlib(encoded));
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == expected);
}

// Invalid /DecodeParms predictor values or bad PNG row tags must return
// nullopt instead of aborting on assertions.
BOOST_AUTO_TEST_CASE(malformed_predictor_rejected)
{
    {
        ast::dict_t parms;
        parms.emplace_back("/Predictor", ast::obj_t(12));
        parms.emplace_back("/Columns", ast::obj_t(0));
        ast::dict_t d;
        d.emplace_back("/Filter", name("/FlateDecode"));
        d.emplace_back("/DecodeParms", ast::obj_t(parms));
        BOOST_TEST(!ypdf::stream::decode(d, zlib("\x00\x01")).has_value());
    }

    {
        // Bad PNG row tag byte (99).
        ast::dict_t parms;
        parms.emplace_back("/Predictor", ast::obj_t(15));
        parms.emplace_back("/Columns", ast::obj_t(2));
        ast::dict_t d;
        d.emplace_back("/Filter", name("/FlateDecode"));
        d.emplace_back("/DecodeParms", ast::obj_t(parms));
        BOOST_TEST(!ypdf::stream::decode(d, zlib(std::string("\x63\x01\x02", 3)))
                        .has_value());
    }
}

// A 1-byte trailing ASCII85 group is malformed and must return nullopt rather
// than aborting on an assertion.
BOOST_AUTO_TEST_CASE(ascii85_truncated_group_rejected)
{
    auto out = ypdf::stream::decode(with_filter("/ASCII85Decode"), "A~>");
    BOOST_TEST(!out.has_value());
}

// /LZWDecode honours /EarlyChange 0 in /DecodeParms.
BOOST_AUTO_TEST_CASE(lzw_early_change_zero_via_decode)
{
    // Encode clear(256), 0..255 with EarlyChange=0 (widens at entry 511), EOD.
    std::string raw;
    uint32_t acc = 0;
    int bits = 0;
    auto put = [&](uint32_t code, int w) {
        acc = (acc << w) | (code & ((1u << w) - 1u));
        bits += w;
        while (bits >= 8) {
            bits -= 8;
            raw.push_back(char((acc >> bits) & 0xffu));
        }
    };

    put(256, 9);
    size_t next = 258;
    int w = 9;
    bool have_prev = false;
    for (uint32_t b = 0; b < 256; ++b) {
        put(b, w);
        if (have_prev && ++next >= (size_t(1) << w))
            ++w;
        have_prev = true;
    }
    put(257, w);
    if (bits > 0)
        raw.push_back(char((acc << (8 - bits)) & 0xffu));

    ast::dict_t parms;
    parms.emplace_back("/EarlyChange", ast::obj_t(0));
    ast::dict_t d;
    d.emplace_back("/Filter", name("/LZWDecode"));
    d.emplace_back("/DecodeParms", ast::obj_t(parms));

    std::string expected;
    for (int i = 0; i < 256; ++i)
        expected.push_back(char(i));

    auto out = ypdf::stream::decode(d, raw);
    BOOST_TEST(out.has_value());
    BOOST_TEST(*out == expected);
}

// Corrupt JPEG data must fail cleanly with nullopt instead of letting
// libjpeg's default error_exit terminate the process.
BOOST_AUTO_TEST_CASE(corrupt_dct_rejected_cleanly)
{
    auto out = ypdf::stream::decode(with_filter("/DCTDecode"), "not a jpeg");
    BOOST_TEST(!out.has_value());

    auto empty = ypdf::stream::decode(with_filter("/DCTDecode"), "");
    BOOST_TEST(!empty.has_value());
}

BOOST_AUTO_TEST_SUITE_END()
