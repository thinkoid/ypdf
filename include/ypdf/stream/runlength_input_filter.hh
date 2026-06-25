// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#ifndef YPDF_IOSTREAMS_RUNLENGTH_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_RUNLENGTH_INPUT_FILTER_HH

#include <ypdf/detail/defs.hh>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

namespace ypdf {
namespace iostreams {

// Input filter for RunLengthDecode streams (PDF spec §7.4.5).  Each run begins
// with a length byte:
//   0..127   -> the next (length + 1) bytes are literal,
//   129..255 -> the next single byte is repeated (257 - length) times,
//   128      -> end of data.
struct runlength_input_filter_t : public boost::iostreams::input_filter
{
    template< typename Source > int get(Source &src)
    {
        namespace bios = boost::iostreams;

        if (eof_)
            return EOF;

        if (run_ == 0) {
            int len = bios::get(src);

            if (len == EOF || len == 0x80)
                return eof_ = true, EOF;

            if (len < 0x80) {
                run_    = len + 1;
                repeat_ = false;
            } else {
                run_    = 0x101 - len;
                repeat_ = true;
                if ((byte_ = bios::get(src)) == EOF)
                    return eof_ = true, EOF;
            }
        }

        --run_;

        if (repeat_)
            return byte_;

        int c = bios::get(src);
        return c == EOF ? (eof_ = true, EOF) : c;
    }

    template< typename Source > void close(Source &)
    {
        run_ = 0, eof_ = false;
    }

private:
    int  run_    = 0;
    int  byte_   = 0;
    bool repeat_ = false;
    bool eof_    = false;
};

} // namespace iostreams
} // namespace ypdf

#endif // YPDF_IOSTREAMS_RUNLENGTH_INPUT_FILTER_HH
