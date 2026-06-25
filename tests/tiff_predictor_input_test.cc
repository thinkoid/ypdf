// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#define BOOST_TEST_MODULE iostreams

#include <cassert>
#include <iostream>

#include <boost/type_index.hpp>
#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <ypdf/stream/tiff_predictor_input_filter.hh>

BOOST_AUTO_TEST_SUITE(tiff_predictor_input)

// TIFF Predictor 2 stores each component sample as the delta from the previous
// same-component sample on the row; decoding is a running sum per component.
static std::string decode(size_t ppl, size_t cpp, size_t bpc,
                          const std::string &input)
{
    io::filtering_istream str;

    str.push(ypdf::iostreams::tiff_predictor_input_filter_t(ppl, cpp, bpc));
    str.push(io::array_source(input.c_str(), input.size()));

    std::string buf;

    for (int c; str && EOF != (c = str.get());)
        buf.append(1, c);

    return buf;
}

// 8-bit, single component: deltas 10,10,10,-5 -> samples 10,20,30,25.
BOOST_AUTO_TEST_CASE(bpc8_one_component)
{
    const std::string in  = std::string("\x0a\x0a\x0a\xfb", 4);
    const std::string out = std::string("\x0a\x14\x1e\x19", 4);
    BOOST_TEST(out == decode(/*ppl*/ 4, /*cpp*/ 1, /*bpc*/ 8, in));
}

// 8-bit, three components (RGB), two pixels: per-component running sum.
BOOST_AUTO_TEST_CASE(bpc8_three_components)
{
    const std::string in  = std::string("\x0a\x14\x1e\x01\x02\x03", 6);
    const std::string out = std::string("\x0a\x14\x1e\x0b\x16\x21", 6);
    BOOST_TEST(out == decode(/*ppl*/ 2, /*cpp*/ 3, /*bpc*/ 8, in));
}

// 16-bit, single component, two pixels: 0x0102, then delta 0x0203 -> 0x0305.
BOOST_AUTO_TEST_CASE(bpc16_one_component)
{
    const std::string in  = std::string("\x01\x02\x02\x03", 4);
    const std::string out = std::string("\x01\x02\x03\x05", 4);
    BOOST_TEST(out == decode(/*ppl*/ 2, /*cpp*/ 1, /*bpc*/ 16, in));
}

// 4-bit, single component, four samples: nibble deltas 1,1,1,1 -> 1,2,3,4.
BOOST_AUTO_TEST_CASE(bpc4_subbyte)
{
    const std::string in  = std::string("\x11\x11", 2);
    const std::string out = std::string("\x12\x34", 2);
    BOOST_TEST(out == decode(/*ppl*/ 4, /*cpp*/ 1, /*bpc*/ 4, in));
}

BOOST_AUTO_TEST_SUITE_END()
