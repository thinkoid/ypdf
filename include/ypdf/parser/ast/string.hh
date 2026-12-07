// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_AST_STRING_HH
#define YPDF_PARSER_AST_STRING_HH

#include <ypdf/detail/defs.hh>

#include <string>

namespace ypdf::parser::ast {

struct string_t : std::string
{
    using base_type = std::string;

    using base_type::base_type;
    using base_type::operator=;

    using base_type::operator[];

    string_t(const std::string &other)
        : base_type(other)
    {
    }
    string_t(std::string &&other) noexcept
        : base_type(std::move(other))
    {
    }
};

// Decode a raw PDF string lexeme -- literal "(...)" or hexadecimal "<...>" --
// into its byte content per ISO 32000-1 §7.3.4.2 / §7.3.4.3.  The AST keeps
// string_t raw so canonical dumps and round-trips stay lossless.
std::string decode_string(const string_t &);

// Decode a PDF text string (UTF-16BE with BOM, UTF-8 with BOM, or
// PDFDocEncoding per ISO 32000-1 §7.9.2.2) into UTF-8.
std::string decode_text_string(const string_t &);

} // namespace ypdf::parser::ast

#endif // YPDF_PARSER_AST_STRING_HH
