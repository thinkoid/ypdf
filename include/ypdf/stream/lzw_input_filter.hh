// -*- mode: c++; -*-

#ifndef YPDF_IOSTREAMS_LZW_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_LZW_INPUT_FILTER_HH

#include <ypdf/detail/defs.hh>
#include <ypdf/stream/lzw_filter_base.hh>

#include <array>
#include <cstdint>
#include <stdexcept>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

namespace ypdf::iostreams {

struct lzw_input_filter_t : ::boost::iostreams::input_filter, lzw_filter_base_t
{
    explicit lzw_input_filter_t(int early_change = 1)
        : early_(early_change != 0)
    {
    }

    template< typename Source > int get(Source &src)
    {
        if (eof)
            return EOF;

        if (stack_pos == 0) {
            code_type code;

            for (;;) {
                code = do_get(src);

                if (code == eod_code) {
                    eof = true;
                    return EOF;
                }

                if (code == clear_code) {
                    next = first_code;
                    bits = min_bits;
                    prev_code = no_code;
                    continue;
                }

                break;
            }

            if (code >= next) {
                // Only code == next (the KwKwK case) is valid, and only when
                // a previous code exists and the table is not yet full.
                if (code > next || prev_code == no_code || next >= max_codes) {
                    eof = true;
                    throw std::runtime_error("corrupt LZW code");
                }

                stack[stack_pos++] = first_byte;
                push_chain(prev_code);
            } else {
                push_chain(uint16_t(code));
            }

            const uint8_t new_first = stack[stack_pos - 1];

            if (prev_code != no_code && next < max_codes) {
                prefix[next] = prev_code;
                suffix[next] = new_first;
                ++next;
            }

            // PDF LZWDecode defaults to EarlyChange=1: widen one entry before
            // the table fills (at 2^bits - 1); EarlyChange=0 widens at 2^bits.
            const size_t limit = (size_t(1) << bits) - (early_ ? 1 : 0);
            if (bits < max_bits && next >= limit)
                ++bits;

            prev_code = uint16_t(code);
            first_byte = new_first;
        }

        return stack[--stack_pos];
    }

    template< typename Source > void close(Source &) { eof = true; }

private:
    static constexpr size_t   max_codes = size_t(1) << max_bits;
    static constexpr uint16_t no_code   = 0xffff;

    void push_chain(uint16_t code)
    {
        while (code >= 256) {
            stack[stack_pos++] = suffix[code];
            code = prefix[code];
        }

        stack[stack_pos++] = uint8_t(code);
    }

    template< typename Source > size_t do_get(Source &src)
    {
        namespace bios = ::boost::iostreams;

        for (int c; pending < bits; pending += 8) {
            if (EOF == (c = bios::get(src)))
                return eod_code;

            buf |= size_t(c) << ((sizeof buf << 3) - pending - 8);
        }

        const size_t code = buf >> ((sizeof buf << 3) - bits);

        buf <<= bits;
        pending -= bits;

        return code;
    }

private:
    std::array< uint16_t, max_codes > prefix{};
    std::array< uint8_t,  max_codes > suffix{};
    std::array< uint8_t,  max_codes > stack{};
    size_t stack_pos = 0;

    uint16_t prev_code = no_code;
    uint8_t  first_byte = 0;

    size_t buf = 0, bits = min_bits, pending = 0, next = first_code;
    bool   early_ = true;
    bool   eof = false;
};

} // namespace ypdf::iostreams

#endif // YPDF_IOSTREAMS_LZW_INPUT_FILTER_HH
