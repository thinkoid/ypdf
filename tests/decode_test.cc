// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE stream

#include <optional>
#include <string>

#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <ypdf/stream/decode.hh>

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
BOOST_AUTO_TEST_CASE(filter_chain_order)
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

BOOST_AUTO_TEST_SUITE_END()
