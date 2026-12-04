// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include "func.hh"

#include <ypdf/stream/decode.hh>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace ypdf::render {

namespace ast   = ypdf::parser::ast;
namespace model = ypdf::model;

namespace {

double
as_num(const ast::obj_t &o, double def = 0.0)
{
    if (const int *i = ast::get_if< int >(o))
        return double(*i);
    if (const double *d = ast::get_if< double >(o))
        return *d;
    return def;
}

std::vector< double >
read_num_array(model::doc_t &doc, const ast::dict_t &d, const char *key)
{
    std::vector< double > v;
    if (const auto *arr = model::resolve_if< ast::array_t >(doc, d, key)) {
        v.reserve(arr->size());
        for (const auto &e : *arr) {
            if (const ast::obj_t *r = model::resolve(doc, e))
                v.push_back(as_num(*r));
        }
    }
    return v;
}

double
lerp_range(double x, double a0, double a1, double b0, double b1)
{
    if (a1 == a0)
        return b0;
    return b0 + (x - a0) * (b1 - b0) / (a1 - a0);
}

uint32_t
read_bits(const uint8_t *buf, size_t buf_len, size_t bit_pos, int bps)
{
    if (bps <= 0 || bps > 32)
        return 0;

    uint32_t acc = 0;
    int rem = bps;
    size_t pos = bit_pos;

    while (rem > 0) {
        const size_t bi = pos >> 3;
        if (bi >= buf_len)
            return acc << rem;
        const int bo = int(pos & 7u);
        const int take = std::min(rem, 8 - bo);
        const uint32_t mask = (1u << take) - 1u;
        const uint32_t chunk = (uint32_t(buf[bi]) >> (8 - bo - take)) & mask;
        acc = (acc << take) | chunk;
        pos += size_t(take);
        rem -= take;
    }

    return acc;
}

// Type 0: Sampled function (ISO 32000-1 §7.10.2).
bool
eval_type0(model::doc_t &doc, const ast::dict_t &dict, const ast::stream_t &raw,
           const std::vector< double > &domain,
           const std::vector< double > &range,
           const std::vector< double > &in,
           std::vector< double > &out)
{
    const auto sizes_d = read_num_array(doc, dict, "/Size");
    if (sizes_d.empty() || sizes_d.size() > 4 || domain.size() < 2 * sizes_d.size())
        return false;

    const size_t m = sizes_d.size();
    std::vector< int > sizes(m);
    for (size_t i = 0; i < m; ++i) {
        sizes[i] = int(sizes_d[i]);
        if (sizes[i] <= 0)
            return false;
    }

    const ast::obj_t *bps_obj = model::resolve(doc, dict, "/BitsPerSample");
    const int bps = bps_obj ? int(as_num(*bps_obj, 8.0)) : 8;
    if (bps != 1 && bps != 2 && bps != 4 && bps != 8 &&
        bps != 12 && bps != 16 && bps != 24 && bps != 32)
        return false;

    if (range.size() < 2 || (range.size() & 1u) != 0)
        return false;
    const size_t n = range.size() / 2;

    std::vector< double > encode = read_num_array(doc, dict, "/Encode");
    if (encode.size() < 2 * m) {
        encode.resize(2 * m);
        for (size_t i = 0; i < m; ++i) {
            encode[2 * i]     = 0.0;
            encode[2 * i + 1] = double(sizes[i] - 1);
        }
    }

    std::vector< double > decode = read_num_array(doc, dict, "/Decode");
    if (decode.size() < 2 * n)
        decode = range;

    const auto resolver = [&](const ast::ref_t &r) { return &model::fetch(doc, r); };
    std::string raw_str(raw.begin(), raw.end());
    const auto decoded = ypdf::stream::decode(dict, raw_str, resolver);
    if (!decoded || decoded->empty())
        return false;

    const auto *buf = reinterpret_cast< const uint8_t * >(decoded->data());
    const size_t buf_len = decoded->size();
    const double max_sample = (bps == 32) ? 4294967295.0 : double((1u << bps) - 1u);

    // Map inputs into sample-grid coordinates.
    int idx0[4]{}, idx1[4]{};
    double frac[4]{};
    for (size_t i = 0; i < m; ++i) {
        const double x = (i < in.size()) ? in[i] : domain[2 * i];
        double e = lerp_range(x, domain[2 * i], domain[2 * i + 1],
                              encode[2 * i], encode[2 * i + 1]);
        e = std::clamp(e, 0.0, double(sizes[i] - 1));
        idx0[i] = int(std::floor(e));
        idx1[i] = std::min(idx0[i] + 1, sizes[i] - 1);
        frac[i] = e - double(idx0[i]);
    }

    // Multilinear interpolation over the 2^m hypercube corners.
    out.assign(n, 0.0);
    const unsigned corners = 1u << m;
    for (unsigned mask = 0; mask < corners; ++mask) {
        double weight = 1.0;
        size_t flat = 0;
        size_t stride = 1;
        for (size_t i = 0; i < m; ++i) {
            const bool hi = ((mask >> i) & 1u) != 0;
            weight *= hi ? frac[i] : (1.0 - frac[i]);
            flat += size_t(hi ? idx1[i] : idx0[i]) * stride;
            stride *= size_t(sizes[i]);
        }
        if (weight == 0.0)
            continue;

        for (size_t j = 0; j < n; ++j) {
            const size_t bit_pos = (flat * n + j) * size_t(bps);
            const uint32_t s = read_bits(buf, buf_len, bit_pos, bps);
            const double val = lerp_range(double(s), 0.0, max_sample,
                                          decode[2 * j], decode[2 * j + 1]);
            out[j] += weight * val;
        }
    }

    return true;
}

// Type 2: Exponential interpolation (ISO 32000-1 §7.10.3).
bool
eval_type2(model::doc_t &doc, const ast::dict_t &dict,
           const std::vector< double > &in,
           std::vector< double > &out)
{
    if (in.empty())
        return false;

    const ast::obj_t *n_obj = model::resolve(doc, dict, "/N");
    if (!n_obj)
        return false;
    const double exp_n = as_num(*n_obj, 1.0);

    std::vector< double > c0 = read_num_array(doc, dict, "/C0");
    std::vector< double > c1 = read_num_array(doc, dict, "/C1");
    if (c0.empty()) c0.push_back(0.0);
    if (c1.empty()) c1.push_back(1.0);
    if (c0.size() != c1.size())
        return false;

    const double x  = in[0];
    const double xn = (exp_n == 1.0) ? x : std::pow(std::max(0.0, x), exp_n);

    out.resize(c0.size());
    for (size_t j = 0; j < c0.size(); ++j)
        out[j] = c0[j] + xn * (c1[j] - c0[j]);
    return true;
}

// Type 3: Stitching function (ISO 32000-1 §7.10.4).
bool
eval_type3(model::doc_t &doc, const ast::dict_t &dict,
           const std::vector< double > &domain,
           const std::vector< double > &in,
           std::vector< double > &out, int depth)
{
    if (in.empty() || domain.size() < 2)
        return false;

    const auto *fns = model::resolve_if< ast::array_t >(doc, dict, "/Functions");
    if (!fns || fns->empty())
        return false;

    const size_t k = fns->size();
    const auto bounds = read_num_array(doc, dict, "/Bounds");
    const auto encode = read_num_array(doc, dict, "/Encode");
    if (bounds.size() + 1 < k || encode.size() < 2 * k)
        return false;

    const double x = in[0];
    size_t i = 0;
    while (i + 1 < k && x >= bounds[i])
        ++i;

    const double b_lo = (i == 0) ? domain[0] : bounds[i - 1];
    const double b_hi = (i + 1 == k) ? domain[1] : bounds[i];
    const double e = lerp_range(x, b_lo, b_hi, encode[2 * i], encode[2 * i + 1]);

    return eval_function(doc, (*fns)[i], { e }, out, depth + 1);
}

// Type 4: PostScript calculator subset (ISO 32000-1 §7.10.5, Table 42).
struct ps_tok_t
{
    enum class kind_t { num, op, proc };
    kind_t kind = kind_t::op;
    double val  = 0.0;
    std::string op;
    std::vector< ps_tok_t > proc;
};

bool
parse_ps_block(const std::string &s, size_t &pos, std::vector< ps_tok_t > &out,
               int depth)
{
    if (depth > 16)
        return false;

    const size_t len = s.size();
    while (pos < len) {
        while (pos < len && std::isspace(static_cast< unsigned char >(s[pos])))
            ++pos;
        if (pos >= len)
            break;

        if (s[pos] == '%') {
            while (pos < len && s[pos] != '\n' && s[pos] != '\r')
                ++pos;
            continue;
        }
        if (s[pos] == '}') {
            ++pos;
            return true;
        }
        if (s[pos] == '{') {
            ++pos;
            ps_tok_t t;
            t.kind = ps_tok_t::kind_t::proc;
            if (!parse_ps_block(s, pos, t.proc, depth + 1))
                return false;
            out.push_back(std::move(t));
            continue;
        }

        const size_t start = pos;
        while (pos < len && !std::isspace(static_cast< unsigned char >(s[pos])) &&
               s[pos] != '{' && s[pos] != '}' && s[pos] != '%')
            ++pos;

        const std::string word = s.substr(start, pos - start);
        char *endp = nullptr;
        const double v = std::strtod(word.c_str(), &endp);
        if (endp && *endp == '\0' && !word.empty()) {
            ps_tok_t t;
            t.kind = ps_tok_t::kind_t::num;
            t.val  = v;
            out.push_back(std::move(t));
        } else {
            ps_tok_t t;
            t.kind = ps_tok_t::kind_t::op;
            t.op   = word;
            out.push_back(std::move(t));
        }
    }
    return true;
}

bool
exec_ps_block(const std::vector< ps_tok_t > &toks, std::vector< double > &st,
              int &budget)
{
    constexpr double kPi = 3.14159265358979323846;

    auto pop1 = [&](double &a) -> bool {
        if (st.empty()) return false;
        a = st.back(); st.pop_back();
        return true;
    };
    auto pop2 = [&](double &a, double &b) -> bool {
        if (st.size() < 2) return false;
        b = st.back(); st.pop_back();
        a = st.back(); st.pop_back();
        return true;
    };

    // Pending procedure tokens for `if` / `ifelse`.
    std::vector< const std::vector< ps_tok_t > * > procs;

    for (const auto &t : toks) {
        if (--budget <= 0 || st.size() > 256)
            return false;

        if (t.kind == ps_tok_t::kind_t::num) {
            st.push_back(t.val);
            continue;
        }
        if (t.kind == ps_tok_t::kind_t::proc) {
            procs.push_back(&t.proc);
            continue;
        }

        const auto &op = t.op;
        double a = 0, b = 0;

        if (op == "add") { if (!pop2(a, b)) return false; st.push_back(a + b); }
        else if (op == "sub") { if (!pop2(a, b)) return false; st.push_back(a - b); }
        else if (op == "mul") { if (!pop2(a, b)) return false; st.push_back(a * b); }
        else if (op == "div") { if (!pop2(a, b) || b == 0.0) return false; st.push_back(a / b); }
        else if (op == "idiv") {
            if (!pop2(a, b) || int(b) == 0) return false;
            st.push_back(double(int(a) / int(b)));
        } else if (op == "mod") {
            if (!pop2(a, b) || int(b) == 0) return false;
            st.push_back(double(int(a) % int(b)));
        } else if (op == "neg") { if (!pop1(a)) return false; st.push_back(-a); }
        else if (op == "abs") { if (!pop1(a)) return false; st.push_back(std::abs(a)); }
        else if (op == "ceiling") { if (!pop1(a)) return false; st.push_back(std::ceil(a)); }
        else if (op == "floor") { if (!pop1(a)) return false; st.push_back(std::floor(a)); }
        else if (op == "round") { if (!pop1(a)) return false; st.push_back(std::floor(a + 0.5)); }
        else if (op == "truncate" || op == "cvi") { if (!pop1(a)) return false; st.push_back(std::trunc(a)); }
        else if (op == "cvr") { /* no-op: stack holds doubles */ }
        else if (op == "sqrt") { if (!pop1(a) || a < 0.0) return false; st.push_back(std::sqrt(a)); }
        else if (op == "sin") { if (!pop1(a)) return false; st.push_back(std::sin(a * kPi / 180.0)); }
        else if (op == "cos") { if (!pop1(a)) return false; st.push_back(std::cos(a * kPi / 180.0)); }
        else if (op == "atan") {
            if (!pop2(a, b)) return false;
            double deg = std::atan2(a, b) * 180.0 / kPi;
            if (deg < 0.0) deg += 360.0;
            st.push_back(deg);
        } else if (op == "exp") { if (!pop2(a, b)) return false; st.push_back(std::pow(a, b)); }
        else if (op == "ln") { if (!pop1(a) || a <= 0.0) return false; st.push_back(std::log(a)); }
        else if (op == "log") { if (!pop1(a) || a <= 0.0) return false; st.push_back(std::log10(a)); }
        else if (op == "eq") { if (!pop2(a, b)) return false; st.push_back(a == b ? 1.0 : 0.0); }
        else if (op == "ne") { if (!pop2(a, b)) return false; st.push_back(a != b ? 1.0 : 0.0); }
        else if (op == "gt") { if (!pop2(a, b)) return false; st.push_back(a > b ? 1.0 : 0.0); }
        else if (op == "ge") { if (!pop2(a, b)) return false; st.push_back(a >= b ? 1.0 : 0.0); }
        else if (op == "lt") { if (!pop2(a, b)) return false; st.push_back(a < b ? 1.0 : 0.0); }
        else if (op == "le") { if (!pop2(a, b)) return false; st.push_back(a <= b ? 1.0 : 0.0); }
        else if (op == "true") { st.push_back(1.0); }
        else if (op == "false") { st.push_back(0.0); }
        else if (op == "and") { if (!pop2(a, b)) return false; st.push_back(double(int(a) & int(b))); }
        else if (op == "or") { if (!pop2(a, b)) return false; st.push_back(double(int(a) | int(b))); }
        else if (op == "xor") { if (!pop2(a, b)) return false; st.push_back(double(int(a) ^ int(b))); }
        else if (op == "not") { if (!pop1(a)) return false; st.push_back(a == 0.0 ? 1.0 : 0.0); }
        else if (op == "bitshift") {
            if (!pop2(a, b)) return false;
            const int s = int(b);
            const uint32_t u = uint32_t(int(a));
            st.push_back(double(s >= 0 ? (u << std::min(s, 31)) : (u >> std::min(-s, 31))));
        } else if (op == "dup") {
            if (st.empty()) return false;
            st.push_back(st.back());
        } else if (op == "pop") {
            if (st.empty()) return false;
            st.pop_back();
        } else if (op == "exch") {
            if (st.size() < 2) return false;
            std::swap(st[st.size() - 1], st[st.size() - 2]);
        } else if (op == "copy") {
            if (!pop1(a)) return false;
            const int n = int(a);
            if (n < 0 || size_t(n) > st.size()) return false;
            const size_t base = st.size() - size_t(n);
            for (int i = 0; i < n; ++i)
                st.push_back(st[base + size_t(i)]);
        } else if (op == "index") {
            if (!pop1(a)) return false;
            const int n = int(a);
            if (n < 0 || size_t(n) >= st.size()) return false;
            st.push_back(st[st.size() - 1 - size_t(n)]);
        } else if (op == "roll") {
            if (!pop2(a, b)) return false;
            const int n = int(a), j = int(b);
            if (n < 0 || size_t(n) > st.size()) return false;
            if (n > 1) {
                const int shift = ((j % n) + n) % n;
                if (shift > 0) {
                    auto first = st.end() - n;
                    std::rotate(first, st.end() - shift, st.end());
                }
            }
        } else if (op == "if") {
            if (procs.empty() || !pop1(a)) return false;
            const auto *p = procs.back(); procs.pop_back();
            if (a != 0.0 && !exec_ps_block(*p, st, budget))
                return false;
        } else if (op == "ifelse") {
            if (procs.size() < 2 || !pop1(a)) return false;
            const auto *p_false = procs.back(); procs.pop_back();
            const auto *p_true  = procs.back(); procs.pop_back();
            const auto *chosen = (a != 0.0) ? p_true : p_false;
            if (!exec_ps_block(*chosen, st, budget))
                return false;
        } else {
            return false;
        }
    }

    return true;
}

bool
eval_type4(model::doc_t &doc, const ast::dict_t &dict, const ast::stream_t &raw,
           const std::vector< double > &in,
           std::vector< double > &out)
{
    const auto resolver = [&](const ast::ref_t &r) { return &model::fetch(doc, r); };
    std::string raw_str(raw.begin(), raw.end());
    const auto decoded = ypdf::stream::decode(dict, raw_str, resolver);
    if (!decoded || decoded->empty())
        return false;

    size_t pos = 0;
    std::vector< ps_tok_t > top;
    if (!parse_ps_block(*decoded, pos, top, 0))
        return false;

    const std::vector< ps_tok_t > *body = &top;
    if (top.size() == 1 && top[0].kind == ps_tok_t::kind_t::proc)
        body = &top[0].proc;

    std::vector< double > st = in;
    int budget = 10000;
    if (!exec_ps_block(*body, st, budget))
        return false;

    out = std::move(st);
    return true;
}

} // namespace

bool
eval_function(model::doc_t &doc, const ast::obj_t &fn_obj,
              const std::vector< double > &in,
              std::vector< double > &out,
              int depth)
{
    if (depth > 16)
        return false;

    const ast::obj_t *resolved = model::resolve(doc, fn_obj);
    if (!resolved)
        return false;

    if (const auto *n = ast::get_if< ast::name_t >(*resolved)) {
        if (*n == "/Identity") {
            out = in;
            return true;
        }
        return false;
    }

    // Array of 1-output functions (e.g., /Shading /Function).
    if (const auto *arr = ast::get_if< ast::array_t >(*resolved)) {
        out.clear();
        out.reserve(arr->size());
        for (const auto &elem : *arr) {
            std::vector< double > sub;
            if (!eval_function(doc, elem, in, sub, depth + 1) || sub.empty())
                return false;
            out.push_back(sub[0]);
        }
        return !out.empty();
    }

    const ast::dict_t *dict = nullptr;
    const ast::stream_t *stream = nullptr;
    if (const auto sv = model::resolve_stream(doc, fn_obj)) {
        dict = sv->dict;
        stream = sv->data;
    } else {
        dict = ast::get_if< ast::dict_t >(*resolved);
    }
    if (!dict)
        return false;

    const ast::obj_t *ft_obj = model::resolve(doc, *dict, "/FunctionType");
    if (!ft_obj)
        return false;
    const int ftype = int(as_num(*ft_obj, -1.0));

    const auto domain = read_num_array(doc, *dict, "/Domain");
    const auto range  = read_num_array(doc, *dict, "/Range");

    // Clamp inputs to /Domain.
    std::vector< double > clamped_in = in;
    for (size_t i = 0; i < clamped_in.size() && 2 * i + 1 < domain.size(); ++i)
        clamped_in[i] = std::clamp(clamped_in[i], domain[2 * i], domain[2 * i + 1]);

    bool ok = false;
    switch (ftype) {
    case 0:
        ok = stream && eval_type0(doc, *dict, *stream, domain, range, clamped_in, out);
        break;
    case 2:
        ok = eval_type2(doc, *dict, clamped_in, out);
        break;
    case 3:
        ok = eval_type3(doc, *dict, domain, clamped_in, out, depth);
        break;
    case 4:
        ok = stream && eval_type4(doc, *dict, *stream, clamped_in, out);
        break;
    default:
        return false;
    }

    if (!ok)
        return false;

    // Clamp outputs to /Range when present.
    if (!range.empty()) {
        const size_t n = range.size() / 2;
        if (out.size() > n)
            out.erase(out.begin(), out.begin() + ptrdiff_t(out.size() - n));
        for (size_t j = 0; j < out.size() && 2 * j + 1 < range.size(); ++j)
            out[j] = std::clamp(out[j], range[2 * j], range[2 * j + 1]);
    }

    return true;
}

} // namespace ypdf::render
