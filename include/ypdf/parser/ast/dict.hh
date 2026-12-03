// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_AST_DICT_HH
#define YPDF_PARSER_AST_DICT_HH

#include <ypdf/detail/defs.hh>

#include <tuple>
#include <vector>

#include <ypdf/parser/ast/name.hh>
#include <ypdf/parser/ast/obj_fwd.hh>

namespace ypdf::parser::ast {

using dict_t = std::vector< std::tuple< name_t, obj_t > >;

dict_t::iterator       find(dict_t &, const char *);
dict_t::const_iterator find(const dict_t &, const char *);

dict_t::iterator       find(dict_t &, const name_t &);
dict_t::const_iterator find(const dict_t &, const name_t &);

obj_t *      lookup(dict_t &, const char *);
const obj_t *lookup(const dict_t &, const char *);

obj_t *      lookup(dict_t &, const name_t &);
const obj_t *lookup(const dict_t &, const name_t &);

bool has(const dict_t &, const char *);
bool has(const dict_t &, const name_t &);

obj_t &      at(dict_t &, const char *);
const obj_t &at(const dict_t &, const char *);

obj_t &      at(dict_t &, const name_t &);
const obj_t &at(const dict_t &, const name_t &);

// Insert-or-reference, the old operator[]: value(d, k) = ...
obj_t &value(dict_t &, const char *);
obj_t &value(dict_t &, const name_t &);

} // namespace ypdf::parser::ast

#endif // YPDF_PARSER_AST_DICT_HH
