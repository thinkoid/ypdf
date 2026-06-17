// -*- mode: c++ -*-

#define BOOST_TEST_MODULE parser

#include <ypdf/parser.hh>

#include <boost/format.hpp>
using fmt = boost::format;

#include <boost/type_index.hpp>
#include <boost/test/unit_test.hpp>
namespace utf = boost::unit_test;

#include <boost/test/data/test_case.hpp>
#include <boost/test/data/monomorphic.hpp>
namespace data = boost::unit_test::data;

#include <iostream>
#include <exception>

BOOST_AUTO_TEST_SUITE(lit)

static const std::vector< std::tuple< std::string, int, size_t, bool > >
char_dataset {
    { "a", 'a', 1, true },
    { "b", 'a', 0, false }
};

BOOST_DATA_TEST_CASE(char_, data::make (char_dataset), s, c, n, b) {
    auto first = s.begin (), iter = first, last = s.end ();
    const auto result = ypdf::parser::lit (first, iter, last, c);

    BOOST_TEST (b == result);
    BOOST_TEST (n == std::distance (first, iter));
}

static const std::vector< std::tuple< std::string, std::string, size_t, bool > >
string_dataset {
    { "a",   "a",     1, true },
    { "aa",  "a",     1, true },
    // A partial match consumes nothing (non-destructive on failure).
    { "a",   "aa",    0, false },
    { "aa",  "aaa",   0, false }
};

BOOST_DATA_TEST_CASE(string_, data::make (string_dataset), s, v, n, b) {
    auto first = s.begin (), iter = first, last = s.end ();
    const auto result = ypdf::parser::lit (first, iter, last, v);

    BOOST_TEST (b == result);
    BOOST_TEST (n == std::distance (first, iter));
}

static const std::vector< std::tuple< std::string, std::string, size_t, bool > >
keyword_dataset {
    { "true",  "true", 4, true  }, // boundary = end of input
    { "true ", "true", 4, true  }, // boundary = whitespace
    { "true]", "true", 4, true  }, // boundary = delimiter
    { "trueX", "true", 0, false }, // regular char -> not a keyword
    { "tru",   "true", 0, false }  // partial -> consumes nothing
};

BOOST_DATA_TEST_CASE(keyword_, data::make (keyword_dataset), s, v, n, b) {
    auto first = s.begin (), iter = first, last = s.end ();
    const auto result = ypdf::parser::keyword (first, iter, last, v);

    BOOST_TEST (b == result);
    BOOST_TEST (n == std::distance (first, iter));
}

BOOST_AUTO_TEST_SUITE_END()
