// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/model/acroform.hh>

#include <unordered_map>
#include <unordered_set>

namespace ypdf::model {

namespace {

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

std::string
extract_value(doc_t &doc, const ast::obj_t &obj)
{
    const ast::obj_t *v = resolve(doc, obj);
    if (!v)
        return {};
    if (const auto *s = ast::get_if< ast::string_t >(*v))
        return ast::decode_text_string(*s);
    if (const auto *n = ast::get_if< ast::name_t >(*v))
        return std::string(*n);
    if (const auto *arr = ast::get_if< ast::array_t >(*v)) {
        std::string joined;
        for (const auto &e : *arr) {
            const std::string item = extract_value(doc, e);
            if (!joined.empty() && !item.empty())
                joined.push_back('\n');
            joined += item;
        }
        return joined;
    }
    return {};
}

struct inherited_t
{
    std::string       name;
    std::string       alt_name;
    std::string       mapping_name;
    ast::name_t       ft;
    int               ff = 0;
    int               q = 0;
    std::string       da;
    int               max_len = 0;
    std::string       value;
    ast::ref_t        field_ref{};
    const ast::dict_t *field_dict = nullptr;
};

struct page_index_t
{
    std::unordered_map< int, int > by_page_num;
    std::unordered_map< int, int > by_annot_num;
    const std::vector< page_t >   *pages = nullptr;

    void resolve_page(doc_t &doc, const ast::ref_t &widget_ref,
                      const ast::dict_t &widget_dict,
                      int &out_page, ast::ref_t &out_page_ref) const
    {
        out_page = -1;
        out_page_ref = {};

        // 1. Direct /P reference on the widget dictionary.
        if (const ast::obj_t *p = ast::lookup(widget_dict, "/P")) {
            if (const auto *pr = ast::get_if< ast::ref_t >(*p)) {
                if (const auto it = by_page_num.find(pr->num);
                    it != by_page_num.end()) {
                    out_page = it->second;
                    out_page_ref = (*pages)[size_t(out_page)].ref;
                    return;
                }
            }
        }

        // 2. Fallback: match widget indirect ref against page /Annots arrays.
        if (widget_ref.num > 0) {
            if (const auto it = by_annot_num.find(widget_ref.num);
                it != by_annot_num.end()) {
                out_page = it->second;
                out_page_ref = (*pages)[size_t(out_page)].ref;
            }
        }
    }
};

void
walk_field(doc_t &doc, const ast::ref_t &node_ref, const ast::dict_t &node_dict,
           inherited_t inh, const page_index_t &pidx,
           std::unordered_set< int > &visited, std::vector< field_t > &out)
{
    if (const auto *t = resolve_if< ast::string_t >(doc, node_dict, "/T")) {
        const std::string part = ast::decode_text_string(*t);
        if (!part.empty()) {
            if (!inh.name.empty())
                inh.name.push_back('.');
            inh.name += part;
        }
        inh.field_ref = node_ref;
        inh.field_dict = &node_dict;
    } else if (!inh.field_dict) {
        inh.field_ref = node_ref;
        inh.field_dict = &node_dict;
    }

    if (const auto *tu = resolve_if< ast::string_t >(doc, node_dict, "/TU"))
        inh.alt_name = ast::decode_text_string(*tu);

    if (const auto *tm = resolve_if< ast::string_t >(doc, node_dict, "/TM"))
        inh.mapping_name = ast::decode_text_string(*tm);

    if (const auto *ft = resolve_if< ast::name_t >(doc, node_dict, "/FT"))
        inh.ft = *ft;

    if (const int *ff = resolve_if< int >(doc, node_dict, "/Ff"))
        inh.ff = *ff;

    if (const int *q = resolve_if< int >(doc, node_dict, "/Q"))
        inh.q = *q;

    if (const auto *da = resolve_if< ast::string_t >(doc, node_dict, "/DA"))
        inh.da = ast::decode_string(*da);

    if (const int *ml = resolve_if< int >(doc, node_dict, "/MaxLen"))
        inh.max_len = *ml;

    if (const ast::obj_t *v = ast::lookup(node_dict, "/V"))
        inh.value = extract_value(doc, *v);

    const auto *kids = resolve_if< ast::array_t >(doc, node_dict, "/Kids");
    if (kids && !kids->empty()) {
        for (const auto &kid : *kids) {
            ast::ref_t kref{};
            if (const auto *r = ast::get_if< ast::ref_t >(kid)) {
                kref = *r;
                if (!visited.insert(r->num).second)
                    continue; // cycle guard
            }

            const auto *kdict = resolve_if< ast::dict_t >(doc, kid);
            if (!kdict)
                continue;

            walk_field(doc, kref, *kdict, inh, pidx, visited, out);
        }
        return;
    }

    // Terminal widget (either merged field+widget or child widget of a field).
    field_t f;
    f.ref          = node_ref;
    f.field_ref    = inh.field_ref;
    f.dict         = &node_dict;
    f.field_dict   = inh.field_dict;
    f.name         = inh.name;
    f.alt_name     = inh.alt_name;
    f.mapping_name = inh.mapping_name;
    f.ft           = inh.ft;
    f.ff           = inh.ff;
    f.q            = inh.q;
    f.da           = inh.da;
    f.max_len      = inh.max_len;
    f.value        = inh.value;
    f.rect         = resolve_rect(doc, node_dict, "/Rect");

    pidx.resolve_page(doc, node_ref, node_dict, f.page, f.page_ref);

    if (const auto *as = resolve_if< ast::name_t >(doc, node_dict, "/AS"))
        f.as = *as;

    if (const auto *mk = resolve_if< ast::dict_t >(doc, node_dict, "/MK")) {
        if (const auto *ca = resolve_if< ast::string_t >(doc, *mk, "/CA"))
            f.mk_ca = ast::decode_text_string(*ca);
    }

    if (const auto *ap = resolve_if< ast::dict_t >(doc, node_dict, "/AP")) {
        if (const ast::obj_t *n = ast::lookup(*ap, "/N")) {
            if (resolve_stream(doc, *n).has_value()) {
                f.has_ap = true;
            } else if (const auto *nd = resolve_if< ast::dict_t >(doc, *n)) {
                f.has_ap = true;
                for (const auto &[k, _] : *nd) {
                    if (k != "/Off")
                        f.on_states.push_back(k);
                }
            }
        }
    }

    out.push_back(std::move(f));
}

} // namespace

acroform_t
acroform(doc_t &doc, const std::vector< page_t > &page_list)
{
    acroform_t af;

    const auto *catalog = resolve_if< ast::dict_t >(doc, doc.trailer, "/Root");
    if (!catalog)
        return af;

    if (const ast::obj_t *perms = resolve(doc, *catalog, "/Perms");
        perms && !ast::is< ast::null_t >(*perms))
        af.has_perms = true;

    const ast::obj_t *af_entry = ast::lookup(*catalog, "/AcroForm");
    if (!af_entry)
        return af;

    if (const auto *r = ast::get_if< ast::ref_t >(*af_entry))
        af.ref = *r;

    const auto *af_dict = resolve_if< ast::dict_t >(doc, *af_entry);
    if (!af_dict)
        return af;
    af.dict = af_dict;

    if (const ast::obj_t *xfa = resolve(doc, *af_dict, "/XFA");
        xfa && !ast::is< ast::null_t >(*xfa))
        af.has_xfa = true;

    if (const bool *na = resolve_if< bool >(doc, *af_dict, "/NeedAppearances"))
        af.need_appearances = *na;

    if (const auto *da = resolve_if< ast::string_t >(doc, *af_dict, "/DA"))
        af.da = ast::decode_string(*da);

    if (const int *q = resolve_if< int >(doc, *af_dict, "/Q"))
        af.q = *q;

    af.dr = resolve_if< ast::dict_t >(doc, *af_dict, "/DR");

    const auto *fields = resolve_if< ast::array_t >(doc, *af_dict, "/Fields");
    if (!fields || fields->empty())
        return af;

    // Index pages and their /Annots once so every widget resolves in O(1).
    page_index_t pidx;
    pidx.pages = &page_list;
    for (size_t i = 0; i < page_list.size(); ++i) {
        const auto &p = page_list[i];
        if (p.ref.num > 0)
            pidx.by_page_num[p.ref.num] = int(i);
        if (!p.dict)
            continue;
        if (const auto *annots = resolve_if< ast::array_t >(doc, *p.dict, "/Annots")) {
            for (const auto &a : *annots) {
                if (const auto *r = ast::get_if< ast::ref_t >(a))
                    pidx.by_annot_num[r->num] = int(i);
            }
        }
    }

    inherited_t base;
    base.da = af.da;
    base.q  = af.q;

    std::unordered_set< int > visited;
    for (const auto &entry : *fields) {
        ast::ref_t fref{};
        if (const auto *r = ast::get_if< ast::ref_t >(entry)) {
            fref = *r;
            if (!visited.insert(r->num).second)
                continue;
        }
        const auto *fdict = resolve_if< ast::dict_t >(doc, entry);
        if (!fdict)
            continue;

        walk_field(doc, fref, *fdict, base, pidx, visited, af.fields);
    }

    return af;
}

acroform_t
acroform(doc_t &doc)
{
    const auto ps = pages(doc);
    return acroform(doc, ps);
}

} // namespace ypdf::model
