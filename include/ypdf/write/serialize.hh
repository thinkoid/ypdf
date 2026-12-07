// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_WRITE_SERIALIZE_HH
#define YPDF_WRITE_SERIALIZE_HH

// Canonical COS serializer for ypdf AST values, indirect objects, and streams
// (ISO 32000-1 §7.3).  Produces spec-compliant PDF syntax: non-scientific
// reals, properly #XX-escaped names, escaped literal/hex/text strings, and
// exact direct /Length on streams.

#include <ypdf/parser/ast.hh>

#include <string>
#include <string_view>

namespace ypdf::write {

namespace ast = ypdf::parser::ast;

// Encode raw bytes as a PDF literal string "(...)" (lossless round-trip
// through ast::decode_string()).
ast::string_t encode_literal_string(std::string_view bytes);

// Encode raw bytes as an uppercase PDF hexadecimal string "<...>".
ast::string_t encode_hex_string(std::string_view bytes);

// Encode UTF-8 text as a PDF text string: PDFDocEncoding literal "(...)" when
// all code points fit PDFDocEncoding, else UTF-16BE with BOM "<FEFF...>".
ast::string_t encode_text_string(std::string_view utf8);

// Format a PDF real number without scientific notation (ISO 32000-1 §7.3.3).
std::string format_real(double v);

// Encode a PDF name with #XX escaping for whitespace, delimiters, #, and
// bytes outside 0x21..0x7E (ISO 32000-1 §7.3.5).
std::string encode_name(const ast::name_t &name);

// Serialize a COS object to PDF syntax.
std::string serialize(const ast::obj_t &obj);

// Serialize a standalone indirect object ("N G obj\n...\nendobj\n").
std::string serialize_iobj(int num, int gen, const ast::obj_t &val);

// Serialize an indirect stream object, setting /Length to data.size().
std::string serialize_stream(int num, int gen, const ast::dict_t &dict,
                             std::string_view data);

} // namespace ypdf::write

#endif // YPDF_WRITE_SERIALIZE_HH
