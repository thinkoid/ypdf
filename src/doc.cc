// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

// Implementation of the document model declared in <ypdf/model/doc.hh>: the
// xref-driven resolution machinery (offset objects, indirect-/Length framing,
// ObjStm extraction) lives here as details of load()/fetch().

#include <ypdf/model/doc.hh>

#include <ypdf/parser/trivia.hh>
#include <ypdf/stream/decode.hh>

#include <boost/iostreams/filtering_stream.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ypdf::model {

namespace {

// Locate the xref entry for an object number: the table is one entry per
// number, ordered by it, so this is a binary search.
const ast::xref_t *
find(const doc_t &doc, int num)
{
    const auto it = std::lower_bound(
        doc.xrefs.begin(), doc.xrefs.end(), num,
        [](const ast::xref_t &x, int n) { return x.ref().num < n; });

    return it != doc.xrefs.end() && it->ref().num == num ? &*it : nullptr;
}

// True iff the parsed object is a dict+stream pair whose /Length is an
// indirect ref -- the one case the linear sweep could only marker-scan.
bool
has_indirect_length(const ast::iobj_t &o)
{
    if (o.body.size() != 2 || !ast::is< ast::stream_t >(o.body[1]))
        return false;

    const auto *d = ast::get_if< ast::dict_t >(o.body[0]);
    return d && ast::get_if< ast::ref_t >(*d, "/Length") != nullptr;
}

// Resolve an indirect /Length to a byte count.  The length object is a plain
// integer (body of one int); anything else is unusable here.
std::optional< std::size_t >
resolve_length(doc_t &doc, const ast::ref_t &ref)
{
    const ast::iobj_t &len = fetch(doc, ref);

    if (len.body.size() == 1)
        if (const int *n = ast::get_if< int >(len.body[0]); n && *n >= 0)
            return std::size_t(*n);

    return {};
}

// Parse the object at x.off as a dict followed by a stream, framing the
// stream with its /Length resolved through the document.  Returns nullopt
// unless it really is a dict + indirect-/Length stream we could resolve --
// resolution is the operation that belongs to this layer; the byte-level
// parser stays length-only and never sees the model.  (Direct-int /Length is
// already the parser's job, so it is intentionally not handled here.)
std::optional< ast::iobj_t >
frame_indirect(doc_t &doc, const ast::basic_xref_t &x)
{
    const char *first = doc.source.begin(), *last = doc.source.end();

    if (x.off < 0 || x.off >= std::distance(first, last))
        return {};

    const char *it = first;
    std::advance(it, x.off);

    parser::error_ctx_t err;

    int num = 0, gen = 0;
    if (!parser::int_(first, it, last, num, err))
        return {};
    parser::trivia(first, it, last);
    if (!parser::int_(first, it, last, gen, err))
        return {};
    parser::trivia(first, it, last);
    if (!parser::keyword(first, it, last, "obj"))
        return {};
    parser::trivia(first, it, last);

    ast::obj_t d;
    if (!parser::obj(first, it, last, d, err))
        return {};

    const auto *dict = ast::get_if< ast::dict_t >(d);
    if (!dict)
        return {};

    const auto *len_ref = ast::get_if< ast::ref_t >(*dict, "/Length");
    if (!len_ref)
        return {};

    const auto len = resolve_length(doc, *len_ref);
    if (!len)
        return {};

    parser::trivia(first, it, last);

    ast::stream_t stream;
    if (!parser::stream_(first, it, last, *len, stream, err))
        return {};

    ast::sequence_t body;
    body.emplace_back(std::move(d));
    body.emplace_back(std::move(stream));

    return ast::iobj_t{ ast::xref_t(x), std::move(body) };
}

// Decrypt a freshly parsed direct/offset indirect object in place if the
// document is encrypted (objects extracted from an ObjStm are NOT decrypted
// individually: the ObjStm stream itself was decrypted as a whole).
void
decrypt_if_needed(doc_t &doc, const ast::basic_xref_t &x, ast::iobj_t &obj)
{
    if (!doc.crypt)
        return;

    const int num = x.ref.num;
    const int gen = x.ref.gen;
    if (num == doc.crypt->encrypt_obj_num)
        return;

    if (obj.body.size() == 2 &&
        ast::is< ast::dict_t >(obj.body[0]) &&
        ast::is< ast::stream_t >(obj.body[1])) {
        auto &dict = boost::get< ast::dict_t >(obj.body[0]);
        auto &stm  = boost::get< ast::stream_t >(obj.body[1]);

        if (const auto *type = ast::get_if< ast::name_t >(dict, "/Type");
            type && *type == "/XRef")
            return;

        const crypt_method_t m = stream_crypt_method(*doc.crypt, doc, dict);
        if (m != crypt_method_t::none && !stm.empty()) {
            const std::string plain = decrypt_bytes(
                *doc.crypt, m, num, gen,
                std::string_view(stm.data(), stm.size()));
            stm.assign(plain.begin(), plain.end());
        }

        decrypt_obj(*doc.crypt, num, gen, obj.body[0]);
        return;
    }

    for (auto &elem : obj.body)
        decrypt_obj(*doc.crypt, num, gen, elem);
}

// Fetch an object at a plain (offset) xref entry.
ast::iobj_t
fetch_basic(doc_t &doc, const ast::basic_xref_t &x)
{
    const char *first = doc.source.begin(), *last = doc.source.end();

    if (x.off < 0 || x.off >= std::distance(first, last))
        return {};

    const char *it = first;
    std::advance(it, x.off);

    ast::iobj_t obj;
    parser::error_ctx_t err;

    if (ypdf::parser::iobj(first, it, last, obj, err)) {
        // A dict+stream whose /Length is an indirect ref was marker-scanned by
        // the linear parser; now that we hold the xref table, re-frame it
        // authoritatively (a no-op for well-formed bytes, a correction when the
        // marker landed early).
        if (has_indirect_length(obj))
            if (auto framed = frame_indirect(doc, x))
                obj = std::move(*framed);

        decrypt_if_needed(doc, x, obj);
        return obj;
    }

    // The naive parse failed -- the classic case is an indirect-/Length stream
    // whose binary data contains an "endstream" sequence, which defeats marker
    // scanning entirely.  Resolving /Length recovers it.
    if (auto framed = frame_indirect(doc, x)) {
        decrypt_if_needed(doc, x, *framed);
        return std::move(*framed);
    }

    return {};
}

// Decode an object stream's raw bytes through its full /Filter chain
// (FlateDecode + /Predictor in practice, but any supported filter), reusing
// the shared dispatcher so this path stays in step with the others.  An
// unknown filter degrades to the raw bytes (best-effort), matching the prior
// lenient behaviour.
std::string
inflate(doc_t &doc, const ast::dict_t &dict, const ast::stream_t &raw)
{
    const auto resolve = [&doc](const ast::ref_t &r) { return &fetch(doc, r); };

    auto in = ypdf::stream::make_filtering_istream(dict, raw, resolve);
    if (!in)
        return std::string(raw.begin(), raw.end()); // best-effort: as-is

    try {
        std::string out{ std::istreambuf_iterator< char >(*in),
                         std::istreambuf_iterator< char >() };
        if (in->bad())
            return {};
        return out;
    } catch (const std::exception &) {
        return {};
    }
}

// Decode and index an ObjStm container once, memoized in doc.objstms.
const objstm_t &
load_objstm(doc_t &doc, int num)
{
    if (const auto it = doc.objstms.find(num); it != doc.objstms.end())
        return it->second;

    // Placeholder first, mirroring doc.cache, so a cyclic container reference
    // lands on an empty table instead of recursing forever.
    auto &slot = doc.objstms.emplace(num, objstm_t{}).first->second;

    const auto *cx = find(doc, num);
    if (!cx || !ast::is< ast::basic_xref_t >(*cx))
        return slot;

    const ast::iobj_t &container = fetch(doc, *cx);

    const auto &body = container.body;
    if (body.size() < 2)
        return slot;

    const auto *dict = ast::get_if< ast::dict_t >(body[0]);
    const auto *raw = ast::get_if< ast::stream_t >(body[1]);
    if (!dict || !raw)
        return slot;

    const int *Np = ast::get_if< int >(*dict, "/N");
    const int *Fp = ast::get_if< int >(*dict, "/First");
    if (!Np || !Fp || *Np < 0 || *Fp < 0)
        return slot;

    const int N = *Np;
    const int first_off = *Fp;

    std::string decoded = inflate(doc, *dict, *raw);
    if (std::size_t(first_off) > decoded.size())
        return slot;

    // header: N pairs of "objnum offset" (offsets relative to /First)
    auto df = decoded.cbegin(), it = df, de = decoded.cend();

    parser::error_ctx_t err;
    std::vector< std::pair< int, int > > table;

    for (int k = 0; k < N; ++k) {
        int onum, ooff;

        ypdf::parser::skipws(df, it, de);
        if (!ypdf::parser::int_(df, it, de, onum, err))
            break;

        ypdf::parser::skipws(df, it, de);
        if (!ypdf::parser::int_(df, it, de, ooff, err))
            break;

        table.emplace_back(onum, ooff);
    }

    slot.decoded = std::move(decoded);
    slot.first = first_off;
    slot.table = std::move(table);

    return slot;
}

// Extract object x.pos from the ObjStm whose container is x.stream.  Both the
// container and its decoded payload/index are memoized, so fetching multiple
// objects from the same ObjStm inflates it once.
ast::iobj_t
fetch_objstm(doc_t &doc, const ast::stream_xref_t &x)
{
    const objstm_t &stm = load_objstm(doc, x.stream.num);

    if (x.pos >= stm.table.size())
        return {};

    const int rel = stm.table[x.pos].second;
    if (rel < 0 ||
        std::size_t(rel) > stm.decoded.size() - std::size_t(stm.first))
        return {};

    auto df = stm.decoded.cbegin(), de = stm.decoded.cend();
    auto ob = df;
    std::advance(ob, std::ptrdiff_t(std::size_t(stm.first) + std::size_t(rel)));

    parser::error_ctx_t err;
    ast::obj_t val;
    if (!ypdf::parser::obj(df, ob, de, val, err))
        return {};

    // One-element body so it renders like any other plain-value object.
    ast::sequence_t body_;
    body_.emplace_back(std::move(val));

    return ast::iobj_t {
        ast::xref_t(ast::basic_xref_t{ { stm.table[x.pos].first, 0 }, 0 }),
        std::move(body_) };
}

// Fetch the object behind an xref entry, uncached.
ast::iobj_t
fetch_uncached(doc_t &doc, const ast::xref_t &x)
{
    if (ast::is< ast::basic_xref_t >(x))
        return fetch_basic(doc, ast::as< ast::basic_xref_t >(x));

    if (ast::is< ast::stream_xref_t >(x))
        return fetch_objstm(doc, ast::as< ast::stream_xref_t >(x));

    return {}; // free entry
}

// Fold a table into canonical form: one entry per object number, ordered by
// it.  Entries must arrive newest-first within a number -- the stable sort
// keeps that one in front and unique() keeps only it: the table becomes the
// document's current state.
void
canonicalize(std::vector< ast::xref_t > &xrefs)
{
    const auto num_of = [](const ast::xref_t &x) {
        return x.ref().num;
    };

    std::ranges::stable_sort(xrefs, {}, num_of);

    const auto xs = std::ranges::unique(xrefs, {}, num_of);
    xrefs.erase(xs.begin(), xs.end());
}

// Load by way of the cross-reference chain; sections arrive startxref-first,
// i.e. newest first.
std::optional< doc_t >
load_xrefs(const char *first, const char *last)
{
    const char *iter = first;

    std::vector< ast::xref_t > xrefs;
    ast::dict_t                trailer;

    if (!ypdf::parse(first, iter, last, xrefs, trailer))
        return {};

    canonicalize(xrefs);

    return doc_t{ { first, last }, std::move(xrefs), std::move(trailer) };
}

// What a linear sweep of the document yields: where every indirect object was
// found, and every trailer dictionary passed on the way -- both in scan order
// (front to back, so the newest of each is the LAST seen) -- plus the newest
// /Type /Catalog object, the root candidate should no trailer name one.
struct sweep_t
{
    std::vector< ast::xref_t > xrefs;
    std::vector< ast::dict_t > trailers;
    std::optional< ast::ref_t > catalog;
};

// Scan the document for indirect objects and trailers.  The parsed bodies are
// dropped: fetch() re-parses from the recorded offsets, which restores the
// indirect-/Length re-framing the scan alone cannot do.
std::optional< sweep_t >
scan(const char *first, const char *last)
{
    const char *iter = first;

    std::vector< ast::iobj_t > objs;
    std::vector< ast::dict_t > trailers;

    if (!ypdf::parse(first, iter, last, objs, trailers) || objs.empty())
        return {};

    std::vector< ast::xref_t > xrefs;
    xrefs.reserve(objs.size());

    std::optional< ast::ref_t > catalog;

    for (const auto &o : objs) {
        xrefs.push_back(o.xref);

        // Incremental updates append, so the last catalog swept is the newest
        // -- the same newest-wins policy the entries and trailers follow.
        if (!o.body.empty()) {
            if (const auto *d = ast::get_if< ast::dict_t >(o.body[0]))
                if (const auto *t = ast::get_if< ast::name_t >(*d, "/Type");
                    t && *t == "/Catalog")
                    catalog = o.xref.ref();
        }
    }

    return sweep_t{ std::move(xrefs), std::move(trailers), catalog };
}

// Reconstruct the canonical table from scanned entries: reverse so that
// newest-first holds within each object number, then fold.
std::vector< ast::xref_t >
repair(std::vector< ast::xref_t > xrefs)
{
    std::ranges::reverse(xrefs);
    canonicalize(xrefs);

    return xrefs;
}

// Pick the trailer that speaks for the document: the newest (last swept) one
// that names a /Root, since that is the entry point the rest of the model
// needs.  Falling back to the newest non-empty one keeps a /Root-less trailer's
// /Encrypt and /ID -- malformed, but this is the path for malformed files.
ast::dict_t
pick_trailer(std::vector< ast::dict_t > trailers)
{
    for (auto &d : trailers | std::views::reverse)
        if (ast::has(d, "/Root"))
            return std::move(d);

    if (!trailers.empty())
        return std::move(trailers.back());

    return {};
}

// Backup load for a broken or missing chain: synthesize the table from where
// the objects were found.
std::optional< doc_t >
load_scan(const char *first, const char *last)
{
    auto swept = scan(first, last);
    if (!swept)
        return {};

    auto trailer = pick_trailer(std::move(swept->trailers));

    // No swept trailer named a /Root: the newest /Type /Catalog object stands
    // in for it, added to whatever trailer was kept so its /Encrypt and /ID
    // survive.  (Stock 3.04 has no such fallback -- it just fails; this
    // extends its newest-/Root-wins policy to the catalog objects themselves.)
    if (!ast::has(trailer, "/Root") && swept->catalog)
        ast::value(trailer, "/Root") = *swept->catalog;

    return doc_t{ { first, last }, repair(std::move(swept->xrefs)),
                  std::move(trailer) };
}

// Locate the "%PDF-" header within the first 1024 bytes (ISO 32000-2 §7.5.2):
// cross-reference offsets are relative to the header start when a file carries
// leading bytes.  Falls back to <first> if no header is present.
const char *
find_pdf_header(const char *first, const char *last)
{
    static constexpr std::string_view magic = "%PDF-";
    const std::ptrdiff_t n = std::distance(first, last);
    const char *limit = first + std::min< std::ptrdiff_t >(n, 1024);
    const char *pos = std::search(first, limit, magic.begin(), magic.end());
    return pos != limit ? pos : first;
}

} // namespace

std::optional< doc_t >
load(const char *first, const char *last, std::string_view password)
{
    first = find_pdf_header(first, last);

    auto doc = load_xrefs(first, last);
    if (!doc)
        doc = load_scan(first, last);
    if (!doc)
        return std::nullopt;

    const auto status = init_crypt(*doc, password, doc->crypt);
    if (status == crypt_status_t::bad_password ||
        status == crypt_status_t::unsupported)
        return std::nullopt;

    return doc;
}

std::optional< doc_t >
load(const char *first, const char *last)
{
    return load(first, last, std::string_view{});
}

const ast::iobj_t &
fetch(doc_t &doc, const ast::xref_t &x)
{
    const int num = x.ref().num;

    if (const auto it = doc.cache.find(num); it != doc.cache.end())
        return it->second;

    // Memoize a placeholder first: a reference cycle (this object reached
    // again while it is being resolved) then lands on the empty body instead
    // of recursing forever.  The node reference is stable across the fetches
    // fetch_uncached performs.
    auto &slot = doc.cache.emplace(num, ast::iobj_t{}).first->second;
    slot = fetch_uncached(doc, x);

    return slot;
}

const ast::iobj_t &
fetch(doc_t &doc, const ast::ref_t &ref)
{
    if (const auto *x = find(doc, ref.num); x && x->ref().gen == ref.gen)
        return fetch(doc, *x);

    // Missing object or stale generation: return a stable empty-bodied object
    // without poisoning doc.cache for the live generation of ref.num.
    static const ast::iobj_t empty{};
    return empty;
}

const ast::obj_t *
resolve(doc_t &doc, const ast::obj_t &obj)
{
    const auto *r = ast::get_if< ast::ref_t >(obj);
    if (!r)
        return &obj;

    const ast::iobj_t &first_io = fetch(doc, *r);
    if (first_io.body.empty())
        return nullptr;

    const ast::obj_t *cur = &first_io.body[0];
    const auto *next = ast::get_if< ast::ref_t >(*cur);
    if (!next)
        return cur; // fast path: single-hop ref, no allocation

    std::vector< int > seen{ r->num };

    while (next) {
        if (std::find(seen.begin(), seen.end(), next->num) != seen.end())
            return nullptr; // reference cycle

        seen.push_back(next->num);

        const ast::iobj_t &io = fetch(doc, *next);
        if (io.body.empty())
            return nullptr;

        cur = &io.body[0];
        next = ast::get_if< ast::ref_t >(*cur);
    }

    return cur;
}

const ast::obj_t *
resolve(doc_t &doc, const ast::dict_t &dict, const char *key)
{
    if (const ast::obj_t *v = ast::lookup(dict, key))
        return resolve(doc, *v);
    return nullptr;
}

const ast::obj_t *
resolve(doc_t &doc, const ast::dict_t &dict, const ast::name_t &key)
{
    return resolve(doc, dict, key.c_str());
}

std::optional< stream_view_t >
resolve_stream(doc_t &doc, const ast::ref_t &ref)
{
    std::vector< int > seen;
    ast::ref_t cur = ref;

    for (;;) {
        if (std::find(seen.begin(), seen.end(), cur.num) != seen.end())
            return std::nullopt;
        seen.push_back(cur.num);

        const ast::iobj_t &io = fetch(doc, cur);
        if (io.body.size() == 2) {
            const auto *d = ast::get_if< ast::dict_t >(io.body[0]);
            const auto *s = ast::get_if< ast::stream_t >(io.body[1]);
            if (d && s)
                return stream_view_t{ d, s };
            return std::nullopt;
        }

        if (io.body.size() == 1)
            if (const auto *next = ast::get_if< ast::ref_t >(io.body[0])) {
                cur = *next;
                continue;
            }

        return std::nullopt;
    }
}

std::optional< stream_view_t >
resolve_stream(doc_t &doc, const ast::obj_t &obj)
{
    if (const auto *r = ast::get_if< ast::ref_t >(obj))
        return resolve_stream(doc, *r);
    return std::nullopt;
}

} // namespace ypdf::model
