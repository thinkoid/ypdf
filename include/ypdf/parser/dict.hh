// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_DICT_HH
#define YPDF_PARSER_DICT_HH

#include <ypdf/detail/defs.hh>

#include <ypdf/parser/ast/dict.hh>
#include <ypdf/parser/ast/name.hh>
#include <ypdf/parser/ast/obj.hh>
#include <ypdf/parser/error.hh>

#include <tuple>

namespace ypdf::parser {

template< typename Iterator >
bool definition(Iterator, Iterator &, Iterator,
                std::tuple< ast::name_t, ast::obj_t > &, error_ctx_t &);

template< typename Iterator >
bool dictionary(Iterator, Iterator &, Iterator, ast::dict_t &, error_ctx_t &);

} // ypdf::parser

#include <ypdf/parser/dict.cc>

#endif // YPDF_PARSER_DICT_HH
