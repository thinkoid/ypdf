// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#define BOOST_TEST_MODULE iostreams

#include <cassert>
#include <iostream>

#include <boost/type_index.hpp>
#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/test/data/test_case.hpp>
#include <boost/test/data/monomorphic.hpp>
namespace data = boost::unit_test::data;

#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <ypdf/stream/runlength_input_filter.hh>

BOOST_AUTO_TEST_SUITE(runlength_input)

// length byte semantics:
//   0..127   -> next (n + 1) bytes are literal
//   129..255 -> next byte repeated (257 - n) times
//   128      -> end of data
static const std::vector< std::tuple< std::string, std::string, bool, bool, bool > >
input_dataset = {
#define T true
#define F false

    // end-of-data marker only
    { std::string("\x80", 1),                          "",  T,  F,  T },

    // literal runs
    { std::string("\x00""A", 2),                      "A",  T,  F,  T },
    { std::string("\x02""ABC", 4),                  "ABC",  T,  F,  T },

    // repeat runs
    { std::string("\xff""A", 2),                     "AA",  T,  F,  T },
    { std::string("\xfe""A", 2),                    "AAA",  T,  F,  T },
    { std::string("\x81""A", 2),  std::string(128, 'A'),    T,  F,  T },

    // mixed, terminated by the end-of-data marker
    { std::string("\x01""AB\xfe""X\x80", 6),     "ABXXX",  T,  F,  T },

    // truncated input (no end-of-data marker) still yields the decoded bytes
    { std::string("\x02""ABC", 4),                  "ABC",  T,  F,  T },

#undef T
#undef F
};

BOOST_DATA_TEST_CASE(
    input, data::make(input_dataset), input, result, eof, bad, fail)
{
    using namespace ypdf;

    io::filtering_istream str;

    str.push(ypdf::iostreams::runlength_input_filter_t());
    str.push(io::array_source(input.c_str(), input.size()));

    std::string buf;

    for (int c; str && EOF != (c = str.get());)
        buf.append(1, c);

    BOOST_TEST(result == buf);

    BOOST_TEST(str.eof() == eof);
    BOOST_TEST(str.bad() == bad);
    BOOST_TEST(str.fail() == fail);
}

BOOST_AUTO_TEST_SUITE_END()
