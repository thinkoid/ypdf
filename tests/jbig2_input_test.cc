// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#define BOOST_TEST_MODULE iostreams

#include <cassert>
#include <string>

#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <ypdf/stream/jbig2_input_filter.hh>

BOOST_AUTO_TEST_SUITE(jbig2_input)

static std::string decode(const std::string &input,
                          std::vector< unsigned char > globals = {})
{
    io::filtering_istream str;

    str.push(ypdf::iostreams::jbig2_input_filter_t(std::move(globals)));
    str.push(io::array_source(input.c_str(), input.size()));

    std::string buf;

    for (int c; str && EOF != (c = str.get());)
        buf.append(1, c);

    return buf;
}

// Empty input decodes to nothing (no page).
BOOST_AUTO_TEST_CASE(empty)
{
    BOOST_TEST(decode("") == std::string());
}

// Non-JBIG2 input is rejected by jbig2dec without yielding a page; the filter
// surfaces this as an empty decode rather than throwing.
BOOST_AUTO_TEST_CASE(not_a_jbig2_stream)
{
    BOOST_TEST(decode("not a jbig2 codestream") == std::string());
}

// A minimal embedded JBIG2 stream: a page-info segment (type 48) plus an
// immediate MMR-coded generic region (type 38) for an 8x4 bitmap whose four
// rows are 0xff, 0x00, 0xf0, 0x0f (1 = black).  The filter inverts the page to
// match xpdf, so the decoded rows are the bitwise complement.
BOOST_AUTO_TEST_CASE(generic_region_8x4)
{
    static const unsigned char stream[] = {
        0x00, 0x00, 0x00, 0x00, 0x30, 0x00, 0x01, 0x00, 0x00, 0x00, 0x13, 0x00,
        0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x26, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x26,
        0xa2, 0x99, 0x86, 0xe4, 0xd5, 0xcd, 0xb0
    };
    const std::string in(reinterpret_cast< const char * >(stream),
                         sizeof stream);

    const std::string out = std::string("\x00\xff\x0f\xf0", 4);

    BOOST_TEST(decode(in) == out);
}

BOOST_AUTO_TEST_SUITE_END()
