// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/content/parse.hh>

#include <ypdf/parser/array.hh>
#include <ypdf/parser/character.hh>
#include <ypdf/parser/dict.hh>
#include <ypdf/parser/iterator_guard.hh>
#include <ypdf/parser/lit.hh>
#include <ypdf/parser/lookahead.hh>
#include <ypdf/parser/name.hh>
#include <ypdf/parser/numeric.hh>
#include <ypdf/parser/string.hh>
#include <ypdf/parser/trivia.hh>

#include <iterator>
#include <utility>

namespace ypdf::content {

namespace {

// Parse one direct COS operand valid inside a content stream (no indirect refs
// and no COS streams -- 's', 'sc', 'sh', etc. are graphics operators).
bool
parse_operand(const char *first, const char *&iter, const char *last,
              ast::obj_t &attr, parser::error_ctx_t &err)
{
    using namespace ypdf::parser;

    if (iter == last)
        return false;

    switch (*iter) {
    case '(': {
        ast::string_t s;
        if (string_(first, iter, last, s, err))
            return attr = std::move(s), true;
        return false;
    }

    case '<': {
        if (lookahead(iter, last, "<<")) {
            ast::dict_t d;
            if (dictionary(first, iter, last, d, err))
                return attr = std::move(d), true;
        } else {
            ast::string_t s;
            if (angular_string(first, iter, last, s, err))
                return attr = std::move(s), true;
        }
        return false;
    }

    case '/': {
        ast::name_t n;
        if (name(first, iter, last, n, err))
            return attr = std::move(n), true;
        return false;
    }

    case '[': {
        ast::array_t a;
        if (array(first, iter, last, a, err))
            return attr = std::move(a), true;
        return false;
    }

    case 't':
    case 'f': {
        bool b = false;
        if (bool_(first, iter, last, b, err))
            return attr = b, true;
        return false;
    }

    case 'n':
        if (keyword(first, iter, last, "null"))
            return attr = ast::null_t{}, true;
        return false;

    case '+':
    case '-':
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9': {
        {
            YPDF_ITERATOR_GUARD(iter);
            double d = 0;
            if (double_(first, iter, last, d, err)) {
                attr = d;
                YPDF_PARSE_SUCCESS;
            }
        }

        int n = 0;
        if (int_(first, iter, last, n, err))
            return attr = n, true;
        return false;
    }

    case '.': {
        double d = 0;
        if (double_(first, iter, last, d, err))
            return attr = d, true;
        return false;
    }

    default:
        return false;
    }
}

// True when a token starting at *iter is a bare operator keyword rather than
// a COS operand (boolean/null keywords are checked before falling through here).
std::string
read_operator(const char *&iter, const char *last)
{
    const char *start = iter;
    while (iter != last && parser::is_regular(*iter))
        ++iter;
    return std::string(start, iter);
}

// Parse an inline image after "BI": key-value pairs until "ID", a single
// whitespace byte (or CRLF), then image bytes until whitespace + "EI" +
// token boundary.  Honours /L or /Length when present and lands on EI.
bool
parse_inline_image(const char *first, const char *&iter, const char *last,
                   op_t &out, parser::error_ctx_t &err)
{
    using namespace ypdf::parser;

    ast::dict_t dict;

    for (;;) {
        trivia(first, iter, last);
        if (iter == last)
            return fail(first, iter, err, "'ID' in inline image");

        if (keyword(first, iter, last, "ID"))
            break;

        ast::name_t key;
        if (!name(first, iter, last, key, err))
            return fail(first, iter, err, "inline image key or 'ID'");

        trivia(first, iter, last);

        ast::obj_t val;
        if (!parse_operand(first, iter, last, val, err))
            return fail(first, iter, err, "inline image value");

        dict.emplace_back(std::move(key), std::move(val));
    }

    // Consume the single whitespace separator after ID (§8.9.7; accept CRLF).
    if (iter != last && is_space(*iter)) {
        const char ws = *iter++;
        if (ws == '\r' && iter != last && *iter == '\n')
            ++iter;
    }

    ast::stream_t data;
    bool framed = false;

    // Honour an explicit /L or /Length when it lands cleanly on whitespace + EI.
    const int *lenp = ast::get_if< int >(dict, "/L");
    if (!lenp)
        lenp = ast::get_if< int >(dict, "/Length");

    if (lenp && *lenp >= 0 &&
        std::size_t(std::distance(iter, last)) >= std::size_t(*lenp)) {
        YPDF_ITERATOR_GUARD(iter);
        const char *data_end = iter + *lenp;
        const char *p = data_end;
        if (p != last && is_space(*p)) {
            while (p != last && is_space(*p))
                ++p;
            if (keyword(first, p, last, "EI")) {
                data.assign(iter, data_end);
                iter = p;
                framed = true;
                YPDF_ITERATOR_RELEASE;
            }
        }
    }

    if (!framed) {
        // Scan for whitespace + "EI" followed by a token boundary.
        const char *start = iter;
        for (; iter != last; ++iter) {
            if (is_space(*iter)) {
                const char *p = iter;
                while (p != last && is_space(*p))
                    ++p;
                if (keyword(first, p, last, "EI")) {
                    data.assign(start, iter);
                    iter = p;
                    framed = true;
                    break;
                }
            }
        }
    }

    if (!framed)
        return fail(first, iter, err, "'EI' (unterminated inline image)");

    out.op = "BI";
    out.operands.clear();
    out.operands.emplace_back(std::move(dict));
    out.operands.emplace_back(std::move(data));
    return true;
}

} // namespace

bool
parse(const char *first, const char *last, std::vector< op_t > &ops,
      parser::error_ctx_t &err)
{
    using namespace ypdf::parser;

    std::vector< op_t >       result;
    std::vector< ast::obj_t > operands;

    const char *iter = first;

    for (trivia(first, iter, last); iter != last; trivia(first, iter, last)) {
        const char c = *iter;

        // Try direct COS operands first (strings, dicts, names, arrays,
        // numbers, and exact boolean/null keywords).
        if (c == '(' || c == '<' || c == '/' || c == '[' || c == '+' ||
            c == '-' || c == '.' || (c >= '0' && c <= '9')) {
            ast::obj_t val;
            if (!parse_operand(first, iter, last, val, err))
                return false;
            operands.emplace_back(std::move(val));
            continue;
        }

        if (c == 't' || c == 'f' || c == 'n') {
            ast::obj_t val;
            if (parse_operand(first, iter, last, val, err)) {
                operands.emplace_back(std::move(val));
                continue;
            }
            // Fall through: e.g. 'n' (endpath), 'f' (fill), 'f*', 'tr', etc.
        }

        if (!is_regular(c))
            return fail(first, iter, err, "content operand or operator");

        std::string tok = read_operator(iter, last);

        if (tok == "BI") {
            op_t img;
            if (!parse_inline_image(first, iter, last, img, err))
                return false;
            result.emplace_back(std::move(img));
            operands.clear();
            continue;
        }

        result.push_back(op_t{ std::move(tok), std::move(operands) });
        operands.clear();
    }

    ops = std::move(result);
    return true;
}

bool
parse(const char *first, const char *last, std::vector< op_t > &ops)
{
    parser::error_ctx_t err;
    return parse(first, last, ops, err);
}

} // namespace ypdf::content
