// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/write/writer.hh>

#include <ypdf/parser/skip.hh>
#include <ypdf/parser/xref.hh>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace ypdf::write {

namespace {

void erase_key(ast::dict_t &d, const char *key)
{
    d.erase(std::remove_if(d.begin(), d.end(),
                           [key](const auto &kv) {
                               return std::get< 0 >(kv) == key;
                           }),
            d.end());
}

// Strip a leading /Crypt filter from a stream dictionary when rewriting a
// decrypted stream as plaintext.
void strip_crypt_filter(ast::dict_t &d)
{
    auto *f = ast::lookup(d, "/Filter");
    if (!f)
        f = ast::lookup(d, "/F");
    if (!f)
        return;

    if (const auto *n = ast::get_if< ast::name_t >(*f); n && *n == "/Crypt") {
        erase_key(d, "/Filter");
        erase_key(d, "/F");
        erase_key(d, "/DecodeParms");
        erase_key(d, "/DP");
        return;
    }

    if (auto *arr = ast::get_if< ast::array_t >(*f);
        arr && !arr->empty()) {
        if (const auto *n0 = ast::get_if< ast::name_t >((*arr)[0]);
            n0 && *n0 == "/Crypt") {
            arr->erase(arr->begin());
            if (arr->empty()) {
                erase_key(d, "/Filter");
                erase_key(d, "/F");
                erase_key(d, "/DecodeParms");
                erase_key(d, "/DP");
            } else {
                auto *dp = ast::lookup(d, "/DecodeParms");
                if (!dp)
                    dp = ast::lookup(d, "/DP");
                if (dp) {
                    if (auto *dpa = ast::get_if< ast::array_t >(*dp);
                        dpa && !dpa->empty())
                        dpa->erase(dpa->begin());
                }
            }
        }
    }
}

struct xref_rec_t
{
    int      num = 0;
    uint64_t off = 0;
    int      gen = 0;
};

// Emit a classic xref table with minimal contiguous subsections (incremental).
void append_classic_xref(std::string &out,
                         const std::vector< xref_rec_t > &recs)
{
    out += "xref\n";

    size_t i = 0;
    while (i < recs.size()) {
        size_t j = i + 1;
        while (j < recs.size() && recs[j].num == recs[j - 1].num + 1)
            ++j;

        out += std::to_string(recs[i].num) + " " + std::to_string(j - i) + "\n";
        for (size_t k = i; k < j; ++k) {
            char line[32];
            std::snprintf(line, sizeof line, "%010llu %05d n \n",
                          static_cast< unsigned long long >(recs[k].off),
                          recs[k].gen);
            out += line;
        }
        i = j;
    }
}

// Emit a single contiguous 0..<size-1> classic xref table per ISO 32000-1 §7.5.4,
// linking free entries for object 0 and any skipped /Encrypt, /XRef, or /ObjStm
// holes.
void append_full_classic_xref(std::string &out,
                              const std::vector< xref_rec_t > &recs,
                              int size)
{
    if (size < 1)
        size = 1;

    std::vector< const xref_rec_t * > by_num(size_t(size), nullptr);
    for (const auto &r : recs) {
        if (r.num > 0 && r.num < size)
            by_num[size_t(r.num)] = &r;
    }

    std::vector< int > next_free(size_t(size), 0);
    int prev_free = 0;
    for (int n = 1; n < size; ++n) {
        if (!by_num[size_t(n)]) {
            next_free[size_t(prev_free)] = n;
            prev_free = n;
        }
    }
    next_free[size_t(prev_free)] = 0;

    out += "xref\n0 " + std::to_string(size) + "\n";
    for (int n = 0; n < size; ++n) {
        char line[32];
        if (const xref_rec_t *r = by_num[size_t(n)]) {
            std::snprintf(line, sizeof line, "%010llu %05d n \n",
                          static_cast< unsigned long long >(r->off),
                          r->gen);
        } else {
            std::snprintf(line, sizeof line, "%010d 65535 f \n",
                          next_free[size_t(n)]);
        }
        out += line;
    }
}

void append_be(std::string &out, uint64_t val, int width)
{
    for (int i = width - 1; i >= 0; --i)
        out.push_back(static_cast< char >((val >> (i * 8)) & 0xff));
}

// Detect prior startxref offset and whether it points to an xref stream
// (as opposed to a classic "xref" table).
bool detect_base_xref(const model::doc_t &doc, off_t &prev_off,
                      bool &is_xref_stream)
{
    const char *first = doc.source.begin();
    const char *last  = doc.source.end();
    const char *iter  = first;
    parser::error_ctx_t err;

    if (!parser::rstartxref(first, iter, last, prev_off, err))
        return false;

    const auto len = std::distance(first, last);
    if (prev_off < 0 || prev_off >= len)
        return false;

    const char *p = first + prev_off;
    parser::skipws(first, p, last);
    if (p == last)
        return false;

    if (std::distance(p, last) >= 4 && std::memcmp(p, "xref", 4) == 0) {
        is_xref_stream = false;
        return true;
    }
    if (std::isdigit(static_cast< unsigned char >(*p))) {
        is_xref_stream = true;
        return true;
    }
    return false;
}

} // namespace

writer_t::writer_t(model::doc_t &doc)
    : doc_(doc)
    , trailer_(doc.trailer)
{
    int max_num = 0;
    for (const auto &x : doc.xrefs) {
        if (x.ref().num > max_num)
            max_num = x.ref().num;
    }
    if (const int *sz = ast::get_if< int >(doc.trailer, "/Size");
        sz && *sz - 1 > max_num)
        max_num = *sz - 1;

    next_num_ = max_num + 1;
}

int
writer_t::alloc_obj()
{
    return next_num_++;
}

ast::ref_t
writer_t::add_object(ast::obj_t val)
{
    const int n = alloc_obj();
    ast::ref_t ref{ n, 0 };
    set_object(ref, std::move(val));
    return ref;
}

ast::ref_t
writer_t::add_stream(ast::dict_t dict, std::string data)
{
    const int n = alloc_obj();
    ast::ref_t ref{ n, 0 };
    set_stream(ref, std::move(dict), std::move(data));
    return ref;
}

void
writer_t::set_object(const ast::ref_t &ref, ast::obj_t val)
{
    if (ref.num >= next_num_)
        next_num_ = ref.num + 1;

    pending_obj_t p;
    p.num = ref.num;
    p.gen = ref.gen;
    p.val = std::move(val);
    p.is_stream = false;
    updates_[ref.num] = std::move(p);
}

void
writer_t::set_stream(const ast::ref_t &ref, ast::dict_t dict, std::string data)
{
    if (ref.num >= next_num_)
        next_num_ = ref.num + 1;

    pending_obj_t p;
    p.num = ref.num;
    p.gen = ref.gen;
    p.val = ast::obj_t(std::move(dict));
    p.is_stream = true;
    p.stream_data = std::move(data);
    updates_[ref.num] = std::move(p);
}

ast::dict_t *
writer_t::edit_dict(const ast::ref_t &ref)
{
    if (ref.num <= 0)
        return nullptr;

    if (const auto it = updates_.find(ref.num); it != updates_.end())
        return ast::get_if< ast::dict_t >(it->second.val);

    const ast::iobj_t &io = model::fetch(doc_, ref);
    if (io.body.empty())
        return nullptr;

    const auto *d = ast::get_if< ast::dict_t >(io.body[0]);
    if (!d)
        return nullptr;

    pending_obj_t p;
    p.num = ref.num;
    p.gen = ref.gen;
    p.val = ast::obj_t(*d);
    if (io.body.size() == 2 && ast::is< ast::stream_t >(io.body[1])) {
        const auto &stm = ast::as< ast::stream_t >(io.body[1]);
        p.is_stream = true;
        p.stream_data.assign(stm.begin(), stm.end());
    }

    auto [it, _] = updates_.emplace(ref.num, std::move(p));
    return ast::get_if< ast::dict_t >(it->second.val);
}

std::string
writer_t::write()
{
    if (doc_.crypt)
        return write_full();
    return write_incremental();
}

std::string
writer_t::write_incremental()
{
    if (doc_.crypt)
        return write_full();

    off_t prev_off = 0;
    bool is_xref_stream = false;
    if (!detect_base_xref(doc_, prev_off, is_xref_stream))
        return write_full();

    std::string out(doc_.source.begin(), doc_.source.end());
    if (!out.empty() && out.back() != '\n' && out.back() != '\r')
        out.push_back('\n');

    std::vector< xref_rec_t > recs;
    recs.reserve(updates_.size() + 1);

    for (const auto &[num, obj] : updates_) {
        const uint64_t off = out.size();
        if (obj.is_stream) {
            const auto *d = ast::get_if< ast::dict_t >(obj.val);
            ast::dict_t empty_d;
            out += serialize_stream(obj.num, obj.gen, d ? *d : empty_d,
                                    obj.stream_data);
        } else {
            out += serialize_iobj(obj.num, obj.gen, obj.val);
        }
        recs.push_back(xref_rec_t{ obj.num, off, obj.gen });
    }

    if (!is_xref_stream) {
        const uint64_t xref_off = out.size();
        append_classic_xref(out, recs);

        ast::dict_t tr = trailer_;
        erase_key(tr, "/XRefStm");
        erase_key(tr, "/Type");
        erase_key(tr, "/W");
        erase_key(tr, "/Index");
        erase_key(tr, "/Filter");
        erase_key(tr, "/DecodeParms");
        erase_key(tr, "/Length");
        ast::value(tr, "/Size") = ast::obj_t(next_num_);
        ast::value(tr, "/Prev") = ast::obj_t(int(prev_off));

        out += "trailer\n";
        out += serialize(ast::obj_t(tr));
        out += "\nstartxref\n";
        out += std::to_string(xref_off);
        out += "\n%%EOF\n";
        return out;
    }

    // ISO 32000-1 §7.5.8.4: base file uses an xref stream, so the incremental
    // update must emit an incremental /Type /XRef stream.
    const int xref_num = alloc_obj();
    const uint64_t xref_off = out.size();
    recs.push_back(xref_rec_t{ xref_num, xref_off, 0 });

    std::sort(recs.begin(), recs.end(),
              [](const xref_rec_t &a, const xref_rec_t &b) {
                  return a.num < b.num;
              });

    uint64_t max_off = xref_off;
    for (const auto &r : recs)
        max_off = std::max(max_off, r.off);
    const int w2 = (max_off > 0xffffffffULL) ? 8 : 4;

    ast::array_t index_arr;
    std::string xdata;
    xdata.reserve(recs.size() * size_t(1 + w2 + 2));

    size_t i = 0;
    while (i < recs.size()) {
        size_t j = i + 1;
        while (j < recs.size() && recs[j].num == recs[j - 1].num + 1)
            ++j;
        index_arr.emplace_back(recs[i].num);
        index_arr.emplace_back(int(j - i));
        for (size_t k = i; k < j; ++k) {
            xdata.push_back(char(1));
            append_be(xdata, recs[k].off, w2);
            append_be(xdata, uint64_t(recs[k].gen), 2);
        }
        i = j;
    }

    ast::dict_t xdict;
    for (const char *keep : { "/Root", "/Info", "/ID" }) {
        if (const ast::obj_t *v = ast::lookup(trailer_, keep))
            ast::value(xdict, keep) = *v;
    }
    ast::value(xdict, "/Type")  = ast::obj_t(ast::name_t("/XRef"));
    ast::value(xdict, "/Size")  = ast::obj_t(next_num_);
    ast::value(xdict, "/Prev")  = ast::obj_t(int(prev_off));
    ast::value(xdict, "/W")     = ast::obj_t(ast::array_t{ 1, w2, 2 });
    ast::value(xdict, "/Index") = ast::obj_t(std::move(index_arr));

    out += serialize_stream(xref_num, 0, xdict, xdata);
    out += "startxref\n";
    out += std::to_string(xref_off);
    out += "\n%%EOF\n";
    return out;
}

std::string
writer_t::write_full()
{
    std::string out = "%PDF-1.7\n%\xe2\xe3\xcf\xd3\n";

    std::vector< xref_rec_t > recs;
    const int enc_num = doc_.crypt ? doc_.crypt->encrypt_obj_num : -1;
    int max_written = 0;

    // 1. Emit all untouched live objects from doc_ (decrypted & unpacked).
    for (const auto &x : doc_.xrefs) {
        if (ast::is< ast::free_xref_t >(x))
            continue;

        const int num = x.ref().num;
        const int gen = x.ref().gen;
        if (num <= 0 || num == enc_num)
            continue;
        if (updates_.count(num))
            continue;

        const ast::iobj_t &io = model::fetch(doc_, x);
        if (io.body.empty())
            continue;

        if (io.body.size() == 2 &&
            ast::is< ast::dict_t >(io.body[0]) &&
            ast::is< ast::stream_t >(io.body[1])) {
            ast::dict_t d = ast::as< ast::dict_t >(io.body[0]);
            if (const auto *t = ast::get_if< ast::name_t >(d, "/Type")) {
                if (*t == "/XRef" || *t == "/ObjStm")
                    continue;
            }
            if (doc_.crypt)
                strip_crypt_filter(d);

            const auto &stm = ast::as< ast::stream_t >(io.body[1]);
            const uint64_t off = out.size();
            out += serialize_stream(num, gen, d,
                                    std::string_view(stm.data(), stm.size()));
            recs.push_back(xref_rec_t{ num, off, gen });
            max_written = std::max(max_written, num);
        } else if (io.body.size() == 1) {
            const uint64_t off = out.size();
            out += serialize_iobj(num, gen, io.body[0]);
            recs.push_back(xref_rec_t{ num, off, gen });
            max_written = std::max(max_written, num);
        }
    }

    // 2. Emit all staged new/updated objects.
    for (const auto &[num, obj] : updates_) {
        const uint64_t off = out.size();
        if (obj.is_stream) {
            const auto *d = ast::get_if< ast::dict_t >(obj.val);
            ast::dict_t empty_d;
            out += serialize_stream(obj.num, obj.gen, d ? *d : empty_d,
                                    obj.stream_data);
        } else {
            out += serialize_iobj(obj.num, obj.gen, obj.val);
        }
        recs.push_back(xref_rec_t{ obj.num, off, obj.gen });
        max_written = std::max(max_written, obj.num);
    }

    std::sort(recs.begin(), recs.end(),
              [](const xref_rec_t &a, const xref_rec_t &b) {
                  return a.num < b.num;
              });

    const int size = std::max(next_num_, max_written + 1);
    const uint64_t xref_off = out.size();
    append_full_classic_xref(out, recs, size);

    ast::dict_t tr;
    for (const char *keep : { "/Root", "/Info", "/ID" }) {
        if (const ast::obj_t *v = ast::lookup(trailer_, keep))
            ast::value(tr, keep) = *v;
    }
    ast::value(tr, "/Size") = ast::obj_t(size);

    out += "trailer\n";
    out += serialize(ast::obj_t(tr));
    out += "\nstartxref\n";
    out += std::to_string(xref_off);
    out += "\n%%EOF\n";
    return out;
}

} // namespace ypdf::write
