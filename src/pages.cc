// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/model/pages.hh>

#include <ypdf/stream/decode.hh>

#include <algorithm>
#include <unordered_set>

namespace ypdf::model {

namespace {

struct inherited_t
{
    std::optional< rect_t > media_box;
    std::optional< rect_t > crop_box;
    const ast::dict_t      *resources = nullptr;
    int                     rotate = 0;
};

std::optional< double >
as_number(doc_t &doc, const ast::obj_t &obj)
{
    const ast::obj_t *v = resolve(doc, obj);
    if (!v)
        return std::nullopt;

    if (const int *i = ast::get_if< int >(*v))
        return double(*i);
    if (const double *d = ast::get_if< double >(*v))
        return *d;

    return std::nullopt;
}

std::optional< rect_t >
resolve_rect(doc_t &doc, const ast::dict_t &dict, const char *key)
{
    const auto *arr = resolve_if< ast::array_t >(doc, dict, key);
    if (!arr || arr->size() != 4)
        return std::nullopt;

    const auto x1 = as_number(doc, (*arr)[0]);
    const auto y1 = as_number(doc, (*arr)[1]);
    const auto x2 = as_number(doc, (*arr)[2]);
    const auto y2 = as_number(doc, (*arr)[3]);
    if (!x1 || !y1 || !x2 || !y2)
        return std::nullopt;

    return rect_t{ *x1, *y1, *x2, *y2 };
}

int
normalize_rotate(int deg)
{
    const int r = ((deg % 360) + 360) % 360;
    return r;
}

void
apply_inheritable(doc_t &doc, const ast::dict_t &dict, inherited_t &inh)
{
    if (auto r = resolve_rect(doc, dict, "/MediaBox"))
        inh.media_box = *r;

    if (auto r = resolve_rect(doc, dict, "/CropBox"))
        inh.crop_box = *r;

    if (const auto *res = resolve_if< ast::dict_t >(doc, dict, "/Resources"))
        inh.resources = res;

    if (const int *rot = resolve_if< int >(doc, dict, "/Rotate"))
        inh.rotate = normalize_rotate(*rot);
}

void
walk(doc_t &doc, const ast::ref_t &ref, const ast::dict_t &dict,
     inherited_t inh, std::unordered_set< int > &visited,
     std::vector< page_t > &out)
{
    apply_inheritable(doc, dict, inh);

    const auto *type = resolve_if< ast::name_t >(doc, dict, "/Type");
    const auto *kids = resolve_if< ast::array_t >(doc, dict, "/Kids");

    const bool is_pages = (type && *type == "/Pages") || (!type && kids);
    const bool is_page  = (type && *type == "/Page");

    if (is_pages && kids) {
        for (const auto &kid : *kids) {
            ast::ref_t kref{};
            if (const auto *r = ast::get_if< ast::ref_t >(kid)) {
                kref = *r;
                if (!visited.insert(r->num).second)
                    continue; // cycle or duplicate node
            }

            const auto *kdict = resolve_if< ast::dict_t >(doc, kid);
            if (!kdict)
                continue;

            walk(doc, kref, *kdict, inh, visited, out);
        }
        return;
    }

    if (is_page) {
        out.push_back(page_t{
            ref, &dict, inh.media_box, inh.crop_box, inh.resources, inh.rotate });
    }
}

std::optional< std::string >
decode_one(doc_t &doc, const ast::obj_t &obj)
{
    const auto sv = resolve_stream(doc, obj);
    if (!sv)
        return std::nullopt;

    const auto resolver = [&doc](const ast::ref_t &r) {
        return &fetch(doc, r);
    };

    std::string raw(sv->data->begin(), sv->data->end());
    return ypdf::stream::decode(*sv->dict, raw, resolver);
}

} // namespace

std::vector< page_t >
pages(doc_t &doc)
{
    std::vector< page_t > out;

    const auto *catalog = resolve_if< ast::dict_t >(doc, doc.trailer, "/Root");
    if (!catalog)
        return out;

    const ast::obj_t *pages_entry = ast::lookup(*catalog, "/Pages");
    if (!pages_entry)
        return out;

    std::unordered_set< int > visited;
    ast::ref_t root_ref{};
    if (const auto *r = ast::get_if< ast::ref_t >(*pages_entry)) {
        root_ref = *r;
        visited.insert(r->num);
    }

    const auto *root_pages = resolve_if< ast::dict_t >(doc, *pages_entry);
    if (!root_pages)
        return out;

    walk(doc, root_ref, *root_pages, inherited_t{}, visited, out);
    return out;
}

std::optional< rect_t >
effective_crop_box(const page_t &page)
{
    auto norm = [](const rect_t &r) {
        return rect_t{ std::min(r.x1, r.x2), std::min(r.y1, r.y2),
                       std::max(r.x1, r.x2), std::max(r.y1, r.y2) };
    };

    if (!page.media_box)
        return page.crop_box ? std::optional< rect_t >(norm(*page.crop_box))
                             : std::nullopt;

    const rect_t m = norm(*page.media_box);
    if (!page.crop_box)
        return m;

    const rect_t c = norm(*page.crop_box);
    const double x1 = std::max(m.x1, c.x1);
    const double y1 = std::max(m.y1, c.y1);
    const double x2 = std::min(m.x2, c.x2);
    const double y2 = std::min(m.y2, c.y2);

    if (x1 < x2 && y1 < y2)
        return rect_t{ x1, y1, x2, y2 };

    return m;
}

std::optional< std::string >
contents(doc_t &doc, const page_t &page)
{
    if (!page.dict)
        return std::nullopt;

    const ast::obj_t *entry = ast::lookup(*page.dict, "/Contents");
    if (!entry)
        return std::string{};

    if (const auto *arr = resolve_if< ast::array_t >(doc, *entry)) {
        std::string combined;
        for (const auto &elem : *arr) {
            if (const auto *v = resolve(doc, elem); v && ast::is< ast::null_t >(*v))
                continue;

            auto part = decode_one(doc, elem);
            if (!part)
                return std::nullopt;

            if (!combined.empty() && !part->empty())
                combined.push_back('\n');
            combined += *part;
        }
        return combined;
    }

    if (const auto *v = resolve(doc, *entry); v && ast::is< ast::null_t >(*v))
        return std::string{};

    return decode_one(doc, *entry);
}

} // namespace ypdf::model
