// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_AST_SEQUENCE_HH
#define YPDF_PARSER_AST_SEQUENCE_HH

#include <ypdf/detail/defs.hh>

#include <ypdf/parser/ast/obj.hh>

#include <vector>

namespace ypdf::parser::ast {

// The body of an indirect object: the ordered run of objects the
// non-validating scanner collects between "obj" and "endobj" (one for a plain
// value, two for a dictionary + stream).  A distinct type from array_t -- which
// is the PDF "[ ]" value -- so the two never conflate; arity/shape validation
// is a separate, later concern.
struct sequence_t : std::vector< obj_t >
{
    using base_type = std::vector< obj_t >;

    using base_type::base_type;
    using base_type::operator=;
};

} // namespace ypdf::parser::ast

#endif // YPDF_PARSER_AST_SEQUENCE_HH
