// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_CONTENT_PARSE_HH
#define YPDF_CONTENT_PARSE_HH

// Content-stream scanner (ISO 32000-1 §7.8.2 and §8.9.7).
//
// Parses a decoded PDF content byte span (a page's /Contents or a Form XObject
// stream) into postfix operations: operands followed by their operator keyword.
// Reuses ypdf::parser's COS operand recognizers without indirect references or
// top-level COS streams, and frames inline images (BI <pairs> ID <bytes> EI)
// as op == "BI" with operands = { dict_t, stream_t }.

#include <ypdf/parser/ast/obj.hh>
#include <ypdf/parser/error.hh>

#include <string>
#include <vector>

namespace ypdf::content {

namespace ast = ypdf::parser::ast;

struct op_t
{
    std::string               op;
    std::vector< ast::obj_t > operands;
};

// Parse [first, last) into <ops>.  Returns true on clean EOF, false on syntax
// error (recording the furthest failure in <err>).
bool parse(const char *first, const char *last, std::vector< op_t > &ops,
           parser::error_ctx_t &err);

// Convenience overload when diagnostics are not needed.
bool parse(const char *first, const char *last, std::vector< op_t > &ops);

} // namespace ypdf::content

#endif // YPDF_CONTENT_PARSE_HH
