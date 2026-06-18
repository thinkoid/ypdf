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
#include <string>

BOOST_AUTO_TEST_SUITE(stream)

static const std::vector< std::tuple< std::string, std::string, bool > >
stream_dataset {
    //   input                          data     success
    { "stream\nhello\nendstream",       "hello", true  }, // EOL before endstream
    { "stream\r\ndata\r\nendstream",    "data",  true  }, // CRLF variant
    { "stream\nhelloendstream",         "hello", true  }, // no EOL before endstream
    { "stream\nendstream",              "",      true  }, // zero-length (was: ran to EOF)
    { "stream\r\nendstream",            "",      true  }, // zero-length, CRLF
    { "stream\nhello",                  "",      false }, // unterminated -> reject
    { "xyz",                            "",      false }, // no "stream" keyword -> reject
};

BOOST_DATA_TEST_CASE(stream_, data::make(stream_dataset), s, dat, success)
{
    auto first = s.begin(), iter = first, last = s.end();

    ast::stream_t attr;
    ypdf::parser::error_ctx_t err;
    const auto    result = ypdf::parser::stream_(first, iter, last, attr, err);

    BOOST_TEST(result == success);

    if (result && success)
        BOOST_TEST(std::string(attr.begin(), attr.end()) == dat);
}

// /Length-authoritative framing: take exactly len bytes, with marker scanning
// only as recovery when the count doesn't land on "endstream".
static const std::vector< std::tuple< std::string, std::size_t, std::string,
                                      bool > >
stream_len_dataset {
    //   input                                  len  data               success
    { "stream\nhello\nendstream",               5,  "hello",            true  }, // exact
    { "stream\nendstream",                      0,  "",                 true  }, // zero-length
    // marker hazard: data legally contains "endstream"; /Length keeps it whole
    // whereas a bare marker scan would truncate at the embedded keyword.
    { "stream\nab endstream cd\nendstream",     15, "ab endstream cd",  true  },
    // wrong /Length (too small): doesn't land on "endstream" -> marker recovery.
    { "stream\nhello\nendstream",               2,  "hello",            true  },
    // /Length past EOF: can't honour it -> marker recovery.
    { "stream\nhi\nendstream",                  100,"hi",               true  },
};

BOOST_DATA_TEST_CASE(stream_len, data::make(stream_len_dataset), s, len, dat,
                     success)
{
    auto first = s.begin(), iter = first, last = s.end();

    ast::stream_t attr;
    ypdf::parser::error_ctx_t err;
    const auto    result =
        ypdf::parser::stream_(first, iter, last, len, attr, err);

    BOOST_TEST(result == success);

    if (result && success)
        BOOST_TEST(std::string(attr.begin(), attr.end()) == dat);
}

BOOST_AUTO_TEST_SUITE_END()
