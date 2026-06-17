// -*- mode: c++ -*-

#define BOOST_TEST_MODULE parser

#include <ypdf/parser.hh>
namespace ast = ypdf::parser::ast;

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

BOOST_AUTO_TEST_SUITE(array)

static const std::vector< std::tuple< std::string, size_t, bool > >
array_dataset {
    //   input          size  success
    { "[]",               0,  true  },
    { "[1 2 3]",          3,  true  },
    { "[ 1  2  3 ]",      3,  true  },
    { "[[1 2] 3]",        2,  true  },
    { "[/A /B /C]",       3,  true  },

    // Comments are whitespace: legal between '[' and elements (trivia).
    { "[%c\n1 2 3]",      3,  true  },
    { "[1 %c\n2 %c\n3]",  3,  true  },

    //
    // Unterminated arrays must be REJECTED.  The closing ']' is required, just
    // as dictionary parsing requires '>>'.  These currently fail: array()
    // exits its loop on iter == last and unconditionally returns true (see
    // parser/array.cc:19-30), so an array with no ']' is wrongly accepted.
    //
    { "[",                0,  false },
    { "[1 2 3",           0,  false },
    { "[1 2 3 ",          0,  false },
    { "[[1 2] 3",         0,  false },

    // not an array at all:
    { "1 2 3",            0,  false },
};

BOOST_DATA_TEST_CASE(array_, data::make(array_dataset), s, size, success)
{
    auto first = s.begin(), iter = first, last = s.end();

    ast::array_t attr;
    ypdf::parser::error_ctx_t err;
    const auto   result = ypdf::parser::array(first, iter, last, attr, err);

    BOOST_TEST(result == success);

    if (result && success)
        BOOST_TEST(attr.size() == size);
}

BOOST_AUTO_TEST_SUITE_END()
