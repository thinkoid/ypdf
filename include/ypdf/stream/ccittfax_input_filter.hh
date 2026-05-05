// -*- mode: c++; -*-

#ifndef YPDF_IOSTREAMS_CCITTFAX_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_CCITTFAX_INPUT_FILTER_HH

#include <ccittfax/ccittfax.h>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

#include <stdexcept>
#include <vector>

namespace ypdf::iostreams {

//
// Input filter for CCITTFaxDecode streams (PDF spec §7.4.6).
//
// libccittfax has no streaming interface — it decodes a complete
// compressed buffer in one call.  This filter therefore accumulates
// the entire compressed source on the first get(), decodes it, and
// then serves subsequent get() calls from the decoded buffer.
//
// params must be populated by the caller from the stream dictionary
// before the filter is pushed onto a filtering_istream.
//
struct ccittfax_input_filter_t : public boost::iostreams::input_filter
{
    explicit ccittfax_input_filter_t(const cf_params_t &params)
        : params_(params)
    { }

    template< typename Source >
    int get(Source &src)
    {
        if (eof_)
            return EOF;

        if (!init_)
            init(src);

        if (pos_ >= decoded_.size())
            return eof_ = true, EOF;

        return static_cast< unsigned char >(decoded_[pos_++]);
    }

    template< typename Source >
    void close(Source &)
    {
        eof_  = false;
        init_ = false;
        pos_  = 0;
        decoded_.clear();
    }

private:
    template< typename Source >
    void init(Source &src)
    {
        namespace bios = boost::iostreams;

        // Accumulate the entire compressed source
        std::vector< char > encoded;
        encoded.reserve(4096);

        for (int c; EOF != (c = bios::get(src));)
            encoded.push_back(static_cast< char >(c));

        if (!encoded.empty()) {
            cf_buffer_t *buf = cfd(encoded.data(), encoded.size(), &params_);

            if (!buf)
                throw std::runtime_error("ccittfax_input_filter: cfd failed");

            const std::size_t nbytes = (buf->pos + 7) >> 3;
            decoded_.assign(buf->buf, buf->buf + nbytes);

            free(buf->buf);
            free(buf);
        }

        init_ = true;
    }

private:
    cf_params_t         params_;
    std::vector< char > decoded_;
    std::size_t         pos_  = 0;
    bool                eof_  = false;
    bool                init_ = false;
};

} // namespace ypdf::iostreams

#endif // YPDF_IOSTREAMS_CCITTFAX_INPUT_FILTER_HH
