// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-parse-obj: parse a single PDF object from argv or stdin using only the
// standalone Layer 1 recursive-descent parser (no doc_t, no file mapping).
//
//     ypdf-parse-obj '<< /Type /Page /MediaBox [0 0 612 792] /Title (Hi\n) >>'
//     echo '[ 1 2.5 (hello) <4142> /Name 3 0 R true null ]' | ypdf-parse-obj
//

#include <ypdf/parser.hh>

#include <cstdio>
#include <iostream>
#include <iterator>
#include <string>

namespace ast    = ypdf::parser::ast;
namespace parser = ypdf::parser;

static void print_obj(const ast::obj_t &obj, int indent = 0);

static void print_indent(int n)
{
    for (int i = 0; i < n; ++i)
        std::printf("  ");
}

static void print_obj(const ast::obj_t &obj, int indent)
{
    boost::apply_visitor(
        ypdf::detail::overloaded_{
            [](const ast::null_t &) { std::printf("null"); },
            [](bool b) { std::printf("bool(%s)", b ? "true" : "false"); },
            [](int n) { std::printf("int(%d)", n); },
            [](double d) { std::printf("real(%.12g)", d); },
            [](const ast::ref_t &r) { std::printf("ref(%d %d R)", r.num, r.gen); },
            [](const ast::name_t &n) { std::printf("name(%s)", n.c_str()); },
            [](const ast::string_t &s) {
                const std::string decoded = ast::decode_string(s);
                std::printf("string(raw=%s, decoded=\"%s\")",
                            s.c_str(), decoded.c_str());
            },
            [](const ast::stream_t &s) {
                std::printf("stream(%zu bytes)", s.size());
            },
            [indent](const ast::array_t &arr) {
                std::printf("array[\n");
                for (const auto &elem : arr) {
                    print_indent(indent + 1);
                    print_obj(elem, indent + 1);
                    std::printf("\n");
                }
                print_indent(indent);
                std::printf("]");
            },
            [indent](const ast::dict_t &dict) {
                std::printf("dict{\n");
                for (const auto &[k, v] : dict) {
                    print_indent(indent + 1);
                    std::printf("%s: ", k.c_str());
                    print_obj(v, indent + 1);
                    std::printf("\n");
                }
                print_indent(indent);
                std::printf("}");
            } },
        obj);
}

int main(int argc, char **argv)
{
    std::string input;

    if (argc == 2) {
        input = argv[1];
    } else if (argc == 1) {
        input.assign(std::istreambuf_iterator< char >(std::cin),
                     std::istreambuf_iterator< char >());
    } else {
        std::fprintf(stderr, "usage: ypdf-parse-obj [pdf-object]\n");
        return 2;
    }

    const char *first = input.data();
    const char *iter  = first;
    const char *last  = first + input.size();

    parser::trivia(first, iter, last);

    ast::obj_t val;
    parser::error_ctx_t err;

    if (!parser::obj(first, iter, last, val, err)) {
        const char *at   = err.offset >= 0 ? first + err.offset : iter;
        const char *what = err.expected ? err.expected : "object";
        parser::expected(first, first, at, last, what, std::cerr);
        return 1;
    }

    print_obj(val);
    std::printf("\n");
    return 0;
}
