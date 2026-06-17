// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/string.hh>
#include <ypdf/parser/character.hh>
#include <ypdf/parser/error.hh>

#include <cctype>

namespace ypdf::parser {

template< typename Iterator >
bool parenthesized_string(Iterator first, Iterator &iter, Iterator last,
                          ast::string_t &attr, error_ctx_t &err)
{
    if (*iter != '(') {
        return fail(first, iter, err, "'('");
    }

    ast::string_t s(1U, *iter++);

    for (; iter != last;) {
        switch (*iter) {
        case '(': {
            ast::string_t tmp;

            if (!parenthesized_string(first, iter, last, tmp, err))
                return false;

            s += tmp;
        } break;

        case ')':
            s += *iter++;
            return attr = std::move(std::move(s)), true;

        case '\\': {
            s += *iter;

            if (++iter == last)
                return false;

            switch (*iter) {
            case 'n':
            case 'r':
            case 't':
            case 'b':
            case 'f':
            case '\\':
            case '(':
            case ')':
                s += *iter++;
                break;

            case '\r':
                s += *iter;

                if (++iter == last)
                    return false;

                if (*iter == '\n')
                    //
                    // Allow \CRLF
                    //
                    s += *iter++;

                break;

            case '\n':
                s += *iter++;
                break;

            default:
                //
                // Octal escape \ddd (1-3 digits) or an unknown escape.  The
                // lexeme is stored raw (undecoded), so copy the bytes and
                // advance past them.  The old condition `*iter < '0' && '7' <
                // *iter` was impossible -> trailing octal digits leaked to the
                // outer loop and an unknown escape char was appended twice.
                //
                if ('0' <= *iter && *iter <= '7') {
                    s += *iter++;

                    if (iter != last && '0' <= *iter && *iter <= '7') {
                        s += *iter++;

                        if (iter != last && '0' <= *iter && *iter <= '7')
                            s += *iter++;
                    }
                } else {
                    s += *iter++;
                }

                break;
            }
        } break;

        default:
            s += *iter++;
            break;
        }
    }

    return fail(first, iter, err, "')' (unterminated string)");
}

template< typename Iterator >
bool angular_string(Iterator first, Iterator &iter, Iterator last,
                    ast::string_t &attr, error_ctx_t &err)
{
    assert(*iter == '<');
    ast::string_t s(1U, *iter++);

    for (; iter != last; ++iter) {
        const char c = *iter;

        //
        // Whitespace between hex digits is allowed and ignored (PDF 7.3.4.3).
        //
        if (is_space(c))
            continue;

        if (std::isxdigit((unsigned char)c)) {
            s += c;
        } else if (c == '>') {
            s += c;
            ++iter;
            attr = std::move(s);

            return true;
        } else
            return fail(first, iter, err, "hex digit or '>'");
    }

    return fail(first, iter, err, "'>' (unterminated hex string)");
}

template< typename Iterator >
bool string_(Iterator first, Iterator &iter, Iterator last, ast::string_t &attr,
             error_ctx_t &err)
{
    if (iter != last) {
        const int c = *iter;

        switch (c) {
        case '(':
            return parenthesized_string(first, iter, last, attr, err);

        case '<':
            return angular_string(first, iter, last, attr, err);

        default:
            break;
        }
    }

    return fail(first, iter, err, "string");
}

} // ypdf::parser
