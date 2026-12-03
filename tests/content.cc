// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE content

#include <ypdf/content/parse.hh>
namespace ast     = ypdf::parser::ast;
namespace content = ypdf::content;

#include <boost/test/unit_test.hpp>

#include <string>
#include <vector>

BOOST_AUTO_TEST_SUITE(content_stream)

static std::vector< content::op_t >
parse_ok(const std::string &s)
{
    std::vector< content::op_t > ops;
    ypdf::parser::error_ctx_t err;
    BOOST_REQUIRE(content::parse(s.data(), s.data() + s.size(), ops, err));
    return ops;
}

// Empty / whitespace / comments-only stream yields zero operations cleanly.
BOOST_AUTO_TEST_CASE(empty_and_comments)
{
    BOOST_TEST(parse_ok("").empty());
    BOOST_TEST(parse_ok("  % comment\n\t% another\r\n").empty());
}

// Classic graphics + text sequence: numbers, names, strings, arrays, dicts,
// booleans, null, and operators that share prefixes with keywords ('n', 'f',
// 'f*', 'true'/'false', quotes).
BOOST_AUTO_TEST_CASE(operators_and_operands)
{
    const std::string s =
        "q\n"
        "1 0 0 1 72 720 cm\n"
        "BT /F1 12.5 Tf (Hello) Tj [(A) -20 (B)] TJ (line) ' ET\n"
        "/Span << /MCID 0 /Flag true /Empty null >> BDC\n"
        "0 0 100 50 re f* n\n"
        "EMC Q\n";

    const auto ops = parse_ok(s);
    BOOST_REQUIRE(ops.size() == 14u);

    BOOST_TEST(ops[0].op == "q");
    BOOST_TEST(ops[0].operands.empty());

    BOOST_TEST(ops[1].op == "cm");
    BOOST_REQUIRE(ops[1].operands.size() == 6u);
    BOOST_TEST(ast::as< int >(ops[1].operands[4]) == 72);

    BOOST_TEST(ops[2].op == "BT");

    BOOST_TEST(ops[3].op == "Tf");
    BOOST_REQUIRE(ops[3].operands.size() == 2u);
    BOOST_TEST(ast::as< ast::name_t >(ops[3].operands[0]) == "/F1");
    BOOST_TEST(ast::as< double >(ops[3].operands[1]) == 12.5);

    BOOST_TEST(ops[4].op == "Tj");
    BOOST_REQUIRE(ops[4].operands.size() == 1u);
    BOOST_TEST(ast::decode_string(ast::as< ast::string_t >(ops[4].operands[0])) == "Hello");

    BOOST_TEST(ops[5].op == "TJ");
    BOOST_REQUIRE(ops[5].operands.size() == 1u);
    BOOST_TEST(ast::as< ast::array_t >(ops[5].operands[0]).size() == 3u);

    BOOST_TEST(ops[6].op == "'");
    BOOST_REQUIRE(ops[6].operands.size() == 1u);

    BOOST_TEST(ops[7].op == "ET");

    BOOST_TEST(ops[8].op == "BDC");
    BOOST_REQUIRE(ops[8].operands.size() == 2u);
    const auto *props = ast::get_if< ast::dict_t >(ops[8].operands[1]);
    BOOST_REQUIRE(props != nullptr);
    BOOST_TEST(*ast::get_if< int >(*props, "/MCID") == 0);
    BOOST_TEST(*ast::get_if< bool >(*props, "/Flag") == true);
    BOOST_TEST(ast::get_if< ast::null_t >(*props, "/Empty") != nullptr);

    BOOST_TEST(ops[9].op == "re");
    BOOST_TEST(ops[10].op == "f*");
    BOOST_TEST(ops[11].op == "n");
    BOOST_TEST(ops[12].op == "EMC");
    BOOST_TEST(ops[13].op == "Q");
}

// Two numbers followed by 'RG' or 'R' must NOT be misparsed as an indirect ref.
BOOST_AUTO_TEST_CASE(no_indirect_ref_in_content_stream)
{
    const auto ops = parse_ok("0 0 1 RG 0 0 R");
    BOOST_REQUIRE(ops.size() == 2u);

    BOOST_TEST(ops[0].op == "RG");
    BOOST_REQUIRE(ops[0].operands.size() == 3u);

    BOOST_TEST(ops[1].op == "R");
    BOOST_REQUIRE(ops[1].operands.size() == 2u);
    BOOST_TEST(ast::is< int >(ops[1].operands[0]));
    BOOST_TEST(ast::is< int >(ops[1].operands[1]));
}

// Inline image: BI <dict pairs> ID <bytes> EI (both marker-scanned and /L-framed
// with embedded " EI " inside binary payload).
BOOST_AUTO_TEST_CASE(inline_image_scan_and_length)
{
    {
        const std::string s =
            "q BI /W 2 /H 2 /BPC 8 /CS /G ID \x01\x02\x03\x04\nEI Q";
        const auto ops = parse_ok(s);
        BOOST_REQUIRE(ops.size() == 3u);
        BOOST_TEST(ops[0].op == "q");
        BOOST_TEST(ops[1].op == "BI");
        BOOST_REQUIRE(ops[1].operands.size() == 2u);

        const auto *d = ast::get_if< ast::dict_t >(ops[1].operands[0]);
        const auto *b = ast::get_if< ast::stream_t >(ops[1].operands[1]);
        BOOST_REQUIRE(d != nullptr);
        BOOST_REQUIRE(b != nullptr);
        BOOST_TEST(*ast::get_if< int >(*d, "/W") == 2);
        BOOST_TEST(std::string(b->begin(), b->end()) == std::string("\x01\x02\x03\x04", 4));
        BOOST_TEST(ops[2].op == "Q");
    }

    {
        const std::string payload("ab EI cd", 8);
        const std::string s =
            "BI /W 4 /H 2 /L 8 ID " + payload + " EI";
        const auto ops = parse_ok(s);
        BOOST_REQUIRE(ops.size() == 1u);
        BOOST_TEST(ops[0].op == "BI");
        const auto *b = ast::get_if< ast::stream_t >(ops[0].operands[1]);
        BOOST_REQUIRE(b != nullptr);
        BOOST_TEST(std::string(b->begin(), b->end()) == payload);
    }
}

// Malformed constructs (unterminated string, stray delimiter, unterminated BI)
// fail cleanly rather than looping or throwing.
BOOST_AUTO_TEST_CASE(malformed_rejected)
{
    std::vector< content::op_t > ops;
    ypdf::parser::error_ctx_t err;

    const std::string bad1 = "(unterminated";
    BOOST_TEST(!content::parse(bad1.data(), bad1.data() + bad1.size(), ops, err));

    const std::string bad2 = "q ] Q";
    BOOST_TEST(!content::parse(bad2.data(), bad2.data() + bad2.size(), ops, err));

    const std::string bad3 = "BI /W 1 ID abc";
    BOOST_TEST(!content::parse(bad3.data(), bad3.data() + bad3.size(), ops, err));
}

BOOST_AUTO_TEST_SUITE_END()
