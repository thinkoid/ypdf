// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#define BOOST_TEST_MODULE iostreams

#include <cassert>
#include <string>

#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <ypdf/stream/jpx_input_filter.hh>

BOOST_AUTO_TEST_SUITE(jpx_input)

static std::string decode(const std::string &input)
{
    io::filtering_istream str;

    str.push(ypdf::iostreams::jpx_input_filter_t());
    str.push(io::array_source(input.c_str(), input.size()));

    std::string buf;

    for (int c; str && EOF != (c = str.get());)
        buf.append(1, c);

    return buf;
}

// Empty input decodes to nothing.
BOOST_AUTO_TEST_CASE(empty)
{
    BOOST_TEST(decode("") == std::string());
}

// Non-JPX input fails to parse a header; the filter surfaces this as an empty
// decode rather than throwing.
BOOST_AUTO_TEST_CASE(not_a_jpx_stream)
{
    BOOST_TEST(decode("not a jpeg2000 codestream") == std::string());
}

// A 4x4 8-bit grayscale image, losslessly encoded to a raw J2K codestream by
// opj_compress (COM/version segment stripped).  It must decode back to the
// original ramp of samples 0x00, 0x10, ... 0xf0.
BOOST_AUTO_TEST_CASE(grayscale_4x4_lossless)
{
    static const unsigned char j2k[] = {
        0xff, 0x4f, 0xff, 0x51, 0x00, 0x29, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
        0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x07, 0x01, 0x01, 0xff, 0x52, 0x00,
        0x0c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x04, 0x04, 0x00, 0x01, 0xff,
        0x5c, 0x00, 0x04, 0x40, 0x40, 0xff, 0x90, 0x00, 0x0a, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x1d, 0x00, 0x01, 0xff, 0x93, 0xdf, 0x80, 0x60, 0x12, 0x0f,
        0x84, 0x96, 0x42, 0xe1, 0xba, 0x6d, 0xf1, 0xcf, 0xbd, 0x07, 0xff, 0xd9
    };
    const std::string in(reinterpret_cast< const char * >(j2k), sizeof j2k);

    std::string out;
    for (int v = 0x00; v <= 0xf0; v += 0x10)
        out.append(1, char(v));

    BOOST_TEST(decode(in) == out);
}

BOOST_AUTO_TEST_SUITE_END()
