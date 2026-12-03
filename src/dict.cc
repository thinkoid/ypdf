// -*- mode: c++; -*-

#include <ypdf/parser/ast/dict.hh>
#include <ypdf/parser/ast/name.hh>
#include <ypdf/parser/ast/obj.hh>

#include <stdexcept>

namespace ypdf::parser::ast {

dict_t::iterator find(dict_t &dict, const char *k)
{
    auto it = dict.begin();
    for (; it != dict.end() && std::get< 0 >(*it).compare(k); ++it)
        ;
    return it;
}

dict_t::const_iterator find(const dict_t &dict, const char *k)
{
    auto it = dict.begin();
    for (; it != dict.end() && std::get< 0 >(*it).compare(k); ++it)
        ;
    return it;
}

dict_t::iterator find(dict_t &dict, const name_t &k)
{
    return find(dict, k.c_str());
}

dict_t::const_iterator find(const dict_t &dict, const name_t &k)
{
    return find(dict, k.c_str());
}

obj_t *lookup(dict_t &dict, const char *k)
{
    const auto it = find(dict, k);
    return it != dict.end() ? &std::get< 1 >(*it) : nullptr;
}

const obj_t *lookup(const dict_t &dict, const char *k)
{
    const auto it = find(dict, k);
    return it != dict.end() ? &std::get< 1 >(*it) : nullptr;
}

obj_t *lookup(dict_t &dict, const name_t &k)
{
    return lookup(dict, k.c_str());
}

const obj_t *lookup(const dict_t &dict, const name_t &k)
{
    return lookup(dict, k.c_str());
}

bool has(const dict_t &dict, const char *s)
{
    return dict.end() != find(dict, s);
}

bool has(const dict_t &dict, const name_t &k)
{
    return has(dict, k.c_str());
}

obj_t &at(dict_t &dict, const char *k)
{
    auto it = find(dict, k);

    if (it == dict.end())
        throw std::out_of_range("dict_t at");

    return std::get< 1 >(*it);
}

const obj_t &at(const dict_t &dict, const char *k)
{
    auto it = find(dict, k);

    if (it == dict.end())
        throw std::out_of_range("dict_t at");

    return std::get< 1 >(*it);
}

obj_t &at(dict_t &dict, const name_t &k)
{
    return at(dict, k.c_str());
}

const obj_t &at(const dict_t &dict, const name_t &k)
{
    return at(dict, k.c_str());
}

obj_t &value(dict_t &dict, const char *k)
{
    auto it = find(dict, k);

    if (it == dict.end()) {
        dict.emplace_back(name_t(k), obj_t());
        it = --dict.end();
    }

    return std::get< 1 >(*it);
}

obj_t &value(dict_t &dict, const name_t &k)
{
    return value(dict, k.c_str());
}

} // namespace ypdf::parser::ast
