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

BOOST_AUTO_TEST_SUITE(string_)

static const std::vector< std::tuple< std::string, std::string, bool > >
dataset {
    {  " (a)",                 "",  false }, // 0
    {  "(",                   "(",  false }, // 1
    {  "(a",                 "(a",  false }, // 2
    {  "(a>",               "(a>",  false }, // 3
    {  "(a)",               "(a)",  true  }, // 4
    {  "(a) ",              "(a)",  true  }, // 5
    {  "((a) ",           "((a) ",  false }, // 6
    {  "(((a) ",         "(((a) ",  false }, // 7
    {  "(((a)) ",       "(((a)) ",  false }, // 8
    {  "((a) ",           "((a) ",  false }, // 9
    {  "((a)) ",          "((a))",  true  }, // 0
    {  "(((a))) ",      "(((a)))",  true  }, // 1
    {  "<",                   "<",  false }, // 2
    {  "<",                   "<",  false }, // 3
    {  "<a",                 "<a",  false }, // 4
    {  "<a.",                 "<a", false }, // 5
    {  "<ab",                "<ab", false }, // 6
    {  "<ab>",              "<ab>", true  }, // 7
    {  "<abc>",            "<abc>", true  }, // 8
    //
    // Whitespace between hex digits is allowed (PDF 7.3.4.3) -- the whole
    // span is consumed (and the whitespace dropped from the stored lexeme).
    //
    {  "<ab cd>",        "<ab cd>", true  }, // 9
    {  "<48 65 6c>",  "<48 65 6c>", true  }, // 10
    {  "< ab >",          "< ab >", true  }, // 11
};

BOOST_DATA_TEST_CASE(string_, data::make (dataset), s, v, b)
{
    using namespace ypdf::parser;

    auto first = s.begin (), iter = first, last = s.end ();

    ast::string_t attr;
    ypdf::parser::error_ctx_t err;
    const auto result = ypdf::parser::string_(first, iter, last, attr, err);

    BOOST_TEST (b == result);
    BOOST_TEST (v.size () == std::distance (first, iter));
}

//
// Escape handling stores the lexeme RAW (undecoded): octal \ddd consumes up to
// three digits; an unknown escape keeps the backslash and copies the char ONCE.
// (The old default doubled an unknown escape char and leaked octal digits.)
//
static const std::vector< std::tuple< std::string, std::string > >
escape_dataset {
    {  "(\\n)",     "(\\n)"   }, // 0  named escape
    {  "(\\z)",     "(\\z)"   }, // 1  unknown escape -- was "(\\zz)"
    {  "(\\1)",     "(\\1)"   }, // 2  1-digit octal
    {  "(\\12)",    "(\\12)"  }, // 3  2-digit octal
    {  "(\\101)",   "(\\101)" }, // 4  3-digit octal
    {  "(a\\)b)",   "(a\\)b)" }, // 5  escaped ) does not close
};

BOOST_DATA_TEST_CASE(escape_, data::make (escape_dataset), s, raw)
{
    using namespace ypdf::parser;

    auto first = s.begin (), iter = first, last = s.end ();

    ast::string_t attr;
    ypdf::parser::error_ctx_t err;
    BOOST_TEST (ypdf::parser::string_ (first, iter, last, attr, err));
    BOOST_TEST (attr == raw);
}

//
// ast::decode_string decodes literal "(...)" and hex "<...>" lexemes per
// ISO 32000-1 §7.3.4.2 / §7.3.4.3 while leaving the AST's raw spelling intact.
//
static const std::vector< std::tuple< std::string, std::string > >
decode_dataset {
    { "()",                          "" },
    { "(hello)",                     "hello" },
    { "((nested))",                  "(nested)" },
    { "(\\n\\r\\t\\b\\f\\(\\)\\\\)", "\n\r\t\b\f()\\" },
    { "(\\z)",                       "z" },         // unknown escape drops backslash
    { "(\\1)",                       std::string(1, '\001') },
    { "(\\12)",                      std::string(1, '\012') },
    { "(\\101)",                     "A" },
    { "(\\053a)",                    "+a" },
    { "(\\400)",                     std::string(1, '\0') }, // high-order overflow ignored
    { "(a\\\nb)",                    "ab" },        // line continuation LF
    { "(a\\\rb)",                    "ab" },        // line continuation CR
    { "(a\\\r\nb)",                  "ab" },        // line continuation CRLF
    { "(a\rb)",                      "a\nb" },      // unescaped CR -> LF
    { "(a\r\nb)",                    "a\nb" },      // unescaped CRLF -> LF
    { "(a\nb)",                      "a\nb" },      // unescaped LF -> LF
    { "<>",                          "" },
    { "<48656C6C6F>",                "Hello" },
    { "<48 65\n6c\t6C 6f>",          "Hello" },     // whitespace ignored
    { "<4>",                         "@" },         // odd trailing digit -> 0x40
    { "<415>",                       "AP" },        // 0x41, 0x50
};

BOOST_DATA_TEST_CASE(decode_, data::make(decode_dataset), raw, expected)
{
    using namespace ypdf::parser;

    auto first = raw.begin(), iter = first, last = raw.end();

    ast::string_t attr;
    error_ctx_t err;
    BOOST_REQUIRE(ypdf::parser::string_(first, iter, last, attr, err));
    BOOST_TEST(ast::decode_string(attr) == expected);
}

BOOST_AUTO_TEST_SUITE_END()
