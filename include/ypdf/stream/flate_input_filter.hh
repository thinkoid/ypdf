// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_IOSTREAMS_FLATE_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_FLATE_INPUT_FILTER_HH

#include <zlib.h>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/operations.hpp>
#include <boost/iostreams/read.hpp>

#include <array>
#include <ios>
#include <memory>
#include <stdexcept>

namespace ypdf::iostreams {

//
// Streaming input filter for FlateDecode streams (ISO 32000-1 §7.4.4) backed
// directly by system zlib (-lz), avoiding a compiled libboost_iostreams
// dependency for portable/mobile builds.
//
struct flate_input_filter_t : public boost::iostreams::multichar_input_filter
{
    struct state_t
    {
        z_stream                  zs{};
        std::array< Bytef, 4096 > in_buf{};
        bool                      inited = false;
        bool                      eof    = false;
        bool                      src_eof = false;

        state_t() = default;

        ~state_t()
        {
            if (inited)
                inflateEnd(&zs);
        }

        state_t(const state_t &) = delete;
        state_t &operator=(const state_t &) = delete;

        void ensure_init()
        {
            if (inited)
                return;

            zs.zalloc   = Z_NULL;
            zs.zfree    = Z_NULL;
            zs.opaque   = Z_NULL;
            zs.avail_in = 0;
            zs.next_in  = Z_NULL;

            if (inflateInit(&zs) != Z_OK)
                throw std::runtime_error("flate_input_filter: inflateInit failed");

            inited = true;
        }

        void reset()
        {
            if (inited) {
                inflateEnd(&zs);
                inited = false;
            }
            zs      = z_stream{};
            eof     = false;
            src_eof = false;
        }
    };

    flate_input_filter_t()
        : state_(std::make_shared< state_t >())
    { }

    flate_input_filter_t(const flate_input_filter_t &)
        : state_(std::make_shared< state_t >())
    { }

    flate_input_filter_t &operator=(const flate_input_filter_t &)
    {
        state_ = std::make_shared< state_t >();
        return *this;
    }

    template< typename Source >
    std::streamsize read(Source &src, char *dest, std::streamsize n)
    {
        namespace bios = boost::iostreams;

        if (n <= 0)
            return 0;

        if (state_->eof)
            return -1;

        state_->ensure_init();

        z_stream &zs = state_->zs;
        zs.next_out  = reinterpret_cast< Bytef * >(dest);
        zs.avail_out = static_cast< uInt >(n);

        while (zs.avail_out > 0) {
            if (zs.avail_in == 0 && !state_->src_eof) {
                const std::streamsize got = bios::read(
                    src,
                    reinterpret_cast< char * >(state_->in_buf.data()),
                    static_cast< std::streamsize >(state_->in_buf.size()));
                if (got <= 0) {
                    state_->src_eof = true;
                } else {
                    zs.next_in  = state_->in_buf.data();
                    zs.avail_in = static_cast< uInt >(got);
                }
            }

            if (zs.avail_in == 0 && state_->src_eof) {
                if (zs.total_in == 0 && zs.total_out == 0) {
                    state_->eof = true;
                    break;
                }
            }

            const int flush = state_->src_eof ? Z_FINISH : Z_NO_FLUSH;
            const int rc    = inflate(&zs, flush);

            if (rc == Z_STREAM_END) {
                state_->eof = true;
                break;
            }

            if (rc == Z_OK)
                continue;

            if (rc == Z_BUF_ERROR) {
                if (zs.avail_out < static_cast< uInt >(n))
                    break;
                if (state_->src_eof) {
                    // Truncated stream with no further progress.
                    if (zs.total_out == 0)
                        throw std::ios_base::failure(
                            "flate_input_filter: truncated zlib stream");
                    state_->eof = true;
                    break;
                }
                continue;
            }

            throw std::ios_base::failure("flate_input_filter: zlib inflate error");
        }

        const std::streamsize produced =
            static_cast< std::streamsize >(static_cast< uInt >(n) - zs.avail_out);
        if (produced == 0 && state_->eof)
            return -1;

        return produced;
    }

    template< typename Source >
    void close(Source &)
    {
        state_->reset();
    }

private:
    std::shared_ptr< state_t > state_;
};

} // namespace ypdf::iostreams

#endif // YPDF_IOSTREAMS_FLATE_INPUT_FILTER_HH
