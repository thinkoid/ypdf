// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#ifndef YPDF_IOSTREAMS_JPX_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_JPX_INPUT_FILTER_HH

#include <ypdf/detail/defs.hh>

#include <cstdint>
#include <cstring>
#include <vector>

#include <openjpeg.h>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

namespace ypdf {
namespace iostreams {

//
// Input filter for JPXDecode streams (JPEG 2000, PDF spec §7.4.9), via
// libopenjp2.  openjpeg decodes a whole image at once, so this filter slurps
// the compressed source on the first get(), decodes, and serves the
// interleaved component samples (packed MSB-first per the component precision).
//
struct jpx_input_filter_t : public boost::iostreams::input_filter
{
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
    // openjpeg memory source: feed the slurped bytes without touching disk.
    struct memsrc_t
    {
        const unsigned char *data;
        OPJ_SIZE_T           size;
        OPJ_SIZE_T           pos;
    };

    static OPJ_SIZE_T mem_read(void *buf, OPJ_SIZE_T n, void *user)
    {
        memsrc_t  *m     = static_cast< memsrc_t * >(user);
        OPJ_SIZE_T avail = m->size - m->pos;
        if (avail == 0)
            return OPJ_SIZE_T(-1); // EOF
        if (n > avail)
            n = avail;
        std::memcpy(buf, m->data + m->pos, n);
        m->pos += n;
        return n;
    }

    static OPJ_OFF_T mem_skip(OPJ_OFF_T n, void *user)
    {
        memsrc_t *m     = static_cast< memsrc_t * >(user);
        OPJ_OFF_T avail = OPJ_OFF_T(m->size - m->pos);
        if (n > avail)
            n = avail;
        m->pos += OPJ_SIZE_T(n);
        return n;
    }

    static OPJ_BOOL mem_seek(OPJ_OFF_T pos, void *user)
    {
        memsrc_t *m = static_cast< memsrc_t * >(user);
        if (pos < 0 || OPJ_SIZE_T(pos) > m->size)
            return OPJ_FALSE;
        m->pos = OPJ_SIZE_T(pos);
        return OPJ_TRUE;
    }

    static void quiet(const char *, void *) { }

    template< typename Source >
    void init(Source &src)
    {
        namespace bios = boost::iostreams;

        std::vector< unsigned char > in;
        in.reserve(4096);

        for (int c; EOF != (c = bios::get(src));)
            in.push_back(static_cast< unsigned char >(c));

        if (!in.empty())
            decode(in);

        init_ = true;
    }

    void decode(const std::vector< unsigned char > &in)
    {
        // A JP2 box-wrapped stream starts with the signature box; otherwise it
        // is a raw J2K codestream.
        OPJ_CODEC_FORMAT fmt = OPJ_CODEC_J2K;
        if (in.size() >= 12 && in[0] == 0x00 && in[1] == 0x00 &&
            in[2] == 0x00 && in[3] == 0x0c && in[4] == 'j' && in[5] == 'P')
            fmt = OPJ_CODEC_JP2;

        opj_codec_t *codec = opj_create_decompress(fmt);
        if (!codec)
            return;

        opj_set_info_handler(codec, quiet, nullptr);
        opj_set_warning_handler(codec, quiet, nullptr);
        opj_set_error_handler(codec, quiet, nullptr);

        opj_dparameters_t params;
        opj_set_default_decoder_parameters(&params);
        if (!opj_setup_decoder(codec, &params)) {
            opj_destroy_codec(codec);
            return;
        }

        memsrc_t      ms{ in.data(), OPJ_SIZE_T(in.size()), 0 };
        opj_stream_t *stream = opj_stream_default_create(OPJ_TRUE);
        opj_stream_set_user_data(stream, &ms, nullptr);
        opj_stream_set_user_data_length(stream, OPJ_UINT64(in.size()));
        opj_stream_set_read_function(stream, mem_read);
        opj_stream_set_skip_function(stream, mem_skip);
        opj_stream_set_seek_function(stream, mem_seek);

        opj_image_t *image = nullptr;
        if (!opj_read_header(stream, codec, &image) ||
            !opj_decode(codec, stream, image) ||
            !opj_end_decompress(codec, stream)) {
            if (image)
                opj_image_destroy(image);
            opj_stream_destroy(stream);
            opj_destroy_codec(codec);
            return;
        }
        opj_stream_destroy(stream);
        opj_destroy_codec(codec);

        const int nc = int(image->numcomps);
        if (nc < 1 || !image->comps[0].data) {
            opj_image_destroy(image);
            return;
        }

        opj_image_comp_t *comps = image->comps;
        const unsigned    w     = comps[0].w;
        const unsigned    h     = comps[0].h;

        const bool sycc = (image->color_space == OPJ_CLRSPC_SYCC ||
                           image->color_space == OPJ_CLRSPC_EYCC) &&
                          nc >= 3;

        decoded_.clear();
        decoded_.reserve(std::size_t(w) * h * nc);

        uint64_t acc     = 0;
        int      accbits = 0;
        auto     flush   = [&]() {
            while (accbits >= 8) {
                decoded_.push_back(
                    static_cast< unsigned char >((acc >> (accbits - 8)) & 0xff));
                accbits -= 8;
            }
            acc &= accbits ? ((uint64_t(1) << accbits) - 1) : 0;
        };

        std::vector< int > pv(nc);
        for (unsigned y = 0; y < h; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                for (int ci = 0; ci < nc; ++ci) {
                    opj_image_comp_t *cp = &comps[ci];
                    unsigned          cx = x;
                    unsigned          cy = y;
                    if (cp->w != w || cp->h != h) {
                        cx = (x * cp->w) / w;
                        cy = (y * cp->h) / h;
                    }
                    int prec = cp->prec ? cp->prec : 8;
                    if (prec > 16)
                        prec = 16;
                    int v = cp->data[std::size_t(cy) * cp->w + cx];
                    if (cp->sgnd)
                        v += 1 << (prec - 1);
                    pv[ci] = v;
                }
                if (sycc) {
                    int p0 = comps[0].prec ? comps[0].prec : 8;
                    if (p0 > 16)
                        p0 = 16;
                    int offset = 1 << (p0 - 1);
                    int upb    = (1 << p0) - 1;
                    int Y      = pv[0];
                    int Cb     = pv[1] - offset;
                    int Cr     = pv[2] - offset;
                    int r      = Y + int(1.402 * Cr);
                    int g      = Y - int(0.344 * Cb) - int(0.714 * Cr);
                    int b      = Y + int(1.772 * Cb);
                    pv[0]      = r < 0 ? 0 : (r > upb ? upb : r);
                    pv[1]      = g < 0 ? 0 : (g > upb ? upb : g);
                    pv[2]      = b < 0 ? 0 : (b > upb ? upb : b);
                }
                for (int ci = 0; ci < nc; ++ci) {
                    int prec = comps[ci].prec ? comps[ci].prec : 8;
                    if (prec > 16)
                        prec = 16;
                    acc = (acc << prec) |
                          uint64_t(pv[ci] & ((1 << prec) - 1));
                    accbits += prec;
                    flush();
                }
            }
            if (accbits & 7) {
                int pad = 8 - (accbits & 7);
                acc <<= pad;
                accbits += pad;
                flush();
            }
        }

        opj_image_destroy(image);
    }

private:
    std::vector< unsigned char > decoded_;
    std::size_t                  pos_  = 0;
    bool                         eof_  = false;
    bool                         init_ = false;
};

} // namespace iostreams
} // namespace ypdf

#endif // YPDF_IOSTREAMS_JPX_INPUT_FILTER_HH
