// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/name.hh>

namespace ypdf::parser {

template< typename Iterator >
bool name(Iterator first, Iterator &iter, Iterator last, ast::name_t &attr,
          error_ctx_t &err)
{
    auto hexval = [](unsigned char c) -> int {
        if ('0' <= c && c <= '9') return c - '0';
        if ('a' <= c && c <= 'f') return c - 'a' + 10;
        if ('A' <= c && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    if (iter != last && *iter == '/') {
        std::stringstream ss;
        ss << *iter;

        for (++iter; iter != last && *iter; ++iter) {
            if (*iter == '#') {
                //
                // #xx is a hex-escaped byte -- decode it, so e.g. /A and /#41
                // yield the same name (they were stored raw -> compared unequal).
                //
                int hi, lo;

                if (++iter == last || (hi = hexval(*iter)) < 0)
                    return fail(first, iter, err, "hex digit in name");

                if (++iter == last || (lo = hexval(*iter)) < 0)
                    return fail(first, iter, err, "hex digit in name");

                ss << char((hi << 4) | lo);
            } else if (is_regular(*iter)) {
                ss << *iter;
            } else {
                break;
            }
        }

        return attr = { ss.str() }, true;
    }

    return fail(first, iter, err, "name");
}

} // ypdf::parser
