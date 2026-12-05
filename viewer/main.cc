// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf: bare-bones, keyboard-driven PDF reader (SDL2 + Cairo).
//
//     ypdf [-v] <file.pdf> [page]
//
// Keys (zathura / vim style):
//   j/k/h/l, Up/Down, wheel: pan (j/k/Up/Down step pages at top/bottom edge)
//   Ctrl-D / Ctrl-U        : half-page down / up
//   Space/PgDn/Right/J     : next page
//   Backspace/PgUp/Left/K  : previous page
//   gg / G / <N>G          : first / last / page N
//   Tab                    : toggle document outline (TOC) overlay
//   Click link             : follow internal PDF link
//   Left-drag / y          : select text (auto-copied to clipboard) / yank
//   Middle/Right-drag      : drag-pan page
//   Ctrl-O / Ctrl-I        : jump backward / forward in jump history
//   a / s / + / - / 0      : fit-page / fit-width / zoom in / out / 100%
//   d                      : toggle 1-up / 2-up side-by-side layout
//   r / R                  : rotate +90 / -90 degrees
//   :                      : command bar (:N jump to page, :q quit)
//   / / ? / n / N          : vim forward/backward search & next/prev match
//   q / Esc                : quit (Esc cancels prompt/TOC or clears search first)
//

#include "render.hh"

#include <ypdf/version.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <SDL.h>
#include <cairo/cairo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace io     = boost::iostreams;
namespace model  = ypdf::model;
namespace render = ypdf::render;

namespace {

constexpr int kStatusHeight = 24;
constexpr int kMargin       = 12;
constexpr int kSpreadGap    = 10;

enum class fit_mode_t { page, width, manual };
enum class input_mode_t { normal, command, search_fwd, search_bwd };

const char *
basename_of(const char *path)
{
    const char *slash = std::strrchr(path, '/');
    return slash ? slash + 1 : path;
}

struct viewer_t
{
    model::doc_t                &doc;
    std::vector< model::page_t > pages;
    render::font_cache_t         fonts;
    std::string                  filename;
    bool                         verbose = false;

    SDL_Window   *win = nullptr;
    SDL_Renderer *ren = nullptr;
    SDL_Texture  *page_tex   = nullptr;
    SDL_Texture  *right_tex  = nullptr;
    SDL_Texture  *status_tex = nullptr;
    SDL_Texture  *toc_tex    = nullptr;
    SDL_Cursor   *cur_arrow  = nullptr;
    SDL_Cursor   *cur_hand   = nullptr;
    SDL_Cursor   *cur_move   = nullptr;
    int           cursor_kind = 0; // 0=arrow, 1=hand, 2=move

    int page_idx       = 0;
    int right_page_idx = -1;
    bool dual_page     = false;
    int extra_rotate   = 0;
    fit_mode_t fit     = fit_mode_t::page;
    double manual_dpi  = 150.0;
    double cur_dpi     = 150.0;

    int left_w = 0, left_h = 0;
    int right_w = 0, right_h = 0;
    int surf_w = 0, surf_h = 0;
    int scroll_x = 0, scroll_y = 0;
    bool pending_scroll_bottom = false;
    int  pending_focus_page    = -1;
    std::optional< model::rect_t > pending_focus_rect;

    input_mode_t mode = input_mode_t::normal;
    std::string  prompt_buf;
    std::string  status_msg;
    std::string  count_buf;
    bool         pending_g = false;

    std::string                       search_query;
    bool                              search_backward = false;
    std::vector< render::search_hit_t > hits;
    int                               hit_idx = -1;

    // Document outline (TOC) overlay, page links, and vim jump history.
    bool                                outline_loaded = false;
    std::vector< render::outline_item_t > outline;
    bool                                toc_open = false;
    bool                                dirty_toc = false;
    int                                 toc_sel = 0;
    int                                 toc_scroll = 0;
    int                                 toc_w = 0, toc_h = 0;
    std::vector< render::link_t >       page_links;
    std::vector< render::link_t >       right_links;
    std::vector< int >                  jump_hist;
    int                                 jump_pos = -1;

    // Text selection & mouse drag-pan state.
    int                 page_text_idx = -1;
    render::page_text_t page_text;
    bool                selecting = false;
    bool                sel_dragged = false;
    int                 sel_page_idx = -1;
    int                 sel_down_rx = 0, sel_down_ry = 0;
    int                 sel_anchor_g = -1;
    int                 sel_end_g    = -1;
    bool                panning = false;
    int                 pan_last_rx = 0, pan_last_ry = 0;

    // 8-page LRU rendered-surface cache + idle adjacent-page prefetch.
    struct cache_entry_t
    {
        int                           page_idx = -1;
        int                           dpi_x10  = 0;
        int                           rot      = 0;
        render::surface_t             surf;
        std::vector< render::link_t > links;
        uint64_t                      stamp    = 0;
    };
    static constexpr size_t      kMaxPageCache = 8;
    std::vector< cache_entry_t > page_cache;
    uint64_t                     cache_clock = 0;

    bool dirty_page   = true;
    bool dirty_status = true;
    bool running      = true;

    viewer_t(model::doc_t &d, std::vector< model::page_t > ps,
             std::string name, int initial_page, bool verb)
        : doc(d), pages(std::move(ps)), filename(std::move(name)),
          verbose(verb), page_idx(initial_page)
    {
    }

    ~viewer_t()
    {
        if (page_tex) SDL_DestroyTexture(page_tex);
        if (right_tex) SDL_DestroyTexture(right_tex);
        if (status_tex) SDL_DestroyTexture(status_tex);
        if (toc_tex) SDL_DestroyTexture(toc_tex);
        if (cur_arrow) SDL_FreeCursor(cur_arrow);
        if (cur_hand) SDL_FreeCursor(cur_hand);
        if (cur_move) SDL_FreeCursor(cur_move);
        if (ren) SDL_DestroyRenderer(ren);
        if (win) SDL_DestroyWindow(win);
    }

    bool init()
    {
        // Prefer native Wayland (when available) so the compositor sees our
        // real PID (enabling window swallowing) and crisp HiDPI scaling; an
        // explicit SDL_VIDEODRIVER environment variable still overrides this.
        SDL_SetHint(SDL_HINT_VIDEODRIVER, "wayland,x11");
        SDL_SetHint(SDL_HINT_APP_NAME, "ypdf");

        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "ypdf: SDL_Init: %s\n", SDL_GetError());
            return false;
        }

        const std::string title = "ypdf — " + filename;
        win = SDL_CreateWindow(
            title.c_str(), SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
            900, 1000, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
        if (!win) {
            std::fprintf(stderr, "ypdf: SDL_CreateWindow: %s\n", SDL_GetError());
            return false;
        }

        ren = SDL_CreateRenderer(
            win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!ren)
            ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!ren) {
            std::fprintf(stderr, "ypdf: SDL_CreateRenderer: %s\n", SDL_GetError());
            return false;
        }

        cur_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
        cur_hand  = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
        cur_move  = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEALL);

        return true;
    }

    void viewport_size(int &vw, int &vh) const
    {
        SDL_GetRendererOutputSize(ren, &vw, &vh);
        vh = std::max(1, vh - kStatusHeight);
    }

    int spread_start(int idx) const
    {
        const int clamped = std::clamp(idx, 0, int(pages.size()) - 1);
        return dual_page ? (clamped & ~1) : clamped;
    }

    int spread_step() const { return dual_page ? 2 : 1; }

    bool page_points(int pidx, double &pw, double &ph) const
    {
        if (pidx < 0 || pidx >= int(pages.size()))
            return false;
        const auto &p = pages[size_t(pidx)];
        const auto box = model::effective_crop_box(p);
        if (!box)
            return false;
        const int rot = (((p.rotate + extra_rotate) % 360) + 360) % 360;
        const bool swapped = (rot == 90 || rot == 270);
        pw = swapped ? (box->y2 - box->y1) : (box->x2 - box->x1);
        ph = swapped ? (box->x2 - box->x1) : (box->y2 - box->y1);
        return pw > 0.0 && ph > 0.0;
    }

    double compute_dpi_for_spread(int left_idx) const
    {
        if (fit == fit_mode_t::manual)
            return manual_dpi;

        double pw = 0.0, ph = 0.0;
        if (!page_points(left_idx, pw, ph))
            return 150.0;

        bool has_right = false;
        if (dual_page && left_idx + 1 < int(pages.size())) {
            double rpw = 0.0, rph = 0.0;
            if (page_points(left_idx + 1, rpw, rph)) {
                pw += rpw;
                ph = std::max(ph, rph);
                has_right = true;
            }
        }

        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        const double avail_w = std::max(64.0, double(vw - 2 * kMargin - (has_right ? kSpreadGap : 0)));
        const double avail_h = std::max(64.0, double(vh - 2 * kMargin));

        const double scale_w = avail_w / pw;
        const double scale_h = avail_h / ph;
        const double scale =
            (fit == fit_mode_t::width) ? scale_w : std::min(scale_w, scale_h);

        return std::clamp(scale * 72.0, 18.0, 600.0);
    }

    double compute_dpi() const { return compute_dpi_for_spread(page_idx); }

    int estimated_max_y() const
    {
        double pw = 0.0, ph = 0.0;
        if (!page_points(page_idx, pw, ph))
            return 0;
        if (dual_page && page_idx + 1 < int(pages.size())) {
            double rpw = 0.0, rph = 0.0;
            if (page_points(page_idx + 1, rpw, rph))
                ph = std::max(ph, rph);
        }

        const int h = std::max(1, int(std::lround(ph * (compute_dpi() / 72.0))));
        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        return std::max(0, h + 2 * kMargin - vh);
    }

    void clamp_scroll()
    {
        int vw = 1, vh = 1;
        viewport_size(vw, vh);

        const int max_x = std::max(0, surf_w + 2 * kMargin - vw);
        const int max_y = std::max(0, surf_h + 2 * kMargin - vh);
        scroll_x = std::clamp(scroll_x, 0, max_x);
        scroll_y = std::clamp(scroll_y, 0, max_y);
    }

    bool pdf_to_surface_for(int pidx, double px, double py, double &sx, double &sy) const
    {
        if (pidx < 0 || pidx >= int(pages.size()))
            return false;
        const auto &p = pages[size_t(pidx)];
        const auto box = model::effective_crop_box(p);
        if (!box)
            return false;
        const double s = std::clamp(cur_dpi, 18.0, 600.0) / 72.0;
        const int rot = (((p.rotate + extra_rotate) % 360) + 360) % 360;
        switch (rot) {
        case 90:
            sx = (py - box->y1) * s;
            sy = (px - box->x1) * s;
            break;
        case 180:
            sx = (box->x2 - px) * s;
            sy = (py - box->y1) * s;
            break;
        case 270:
            sx = (box->y2 - py) * s;
            sy = (box->x2 - px) * s;
            break;
        default:
            sx = (px - box->x1) * s;
            sy = (box->y2 - py) * s;
            break;
        }
        return true;
    }

    bool surface_to_pdf_for(int pidx, double sx, double sy, double &px, double &py) const
    {
        if (pidx < 0 || pidx >= int(pages.size()))
            return false;
        const auto &p = pages[size_t(pidx)];
        const auto box = model::effective_crop_box(p);
        if (!box)
            return false;
        const double s = std::clamp(cur_dpi, 18.0, 600.0) / 72.0;
        const int rot = (((p.rotate + extra_rotate) % 360) + 360) % 360;
        switch (rot) {
        case 90:
            px = box->x1 + sy / s;
            py = box->y1 + sx / s;
            break;
        case 180:
            px = box->x2 - sx / s;
            py = box->y1 + sy / s;
            break;
        case 270:
            px = box->x2 - sy / s;
            py = box->y2 - sx / s;
            break;
        default:
            px = box->x1 + sx / s;
            py = box->y2 - sy / s;
            break;
        }
        return true;
    }

    void page_origin(int &ox, int &oy) const
    {
        int rw = 1, rh = 1;
        SDL_GetRendererOutputSize(ren, &rw, &rh);
        const int vh = std::max(1, rh - kStatusHeight);
        ox = (surf_w + 2 * kMargin <= rw) ? (rw - surf_w) / 2 : (kMargin - scroll_x);
        oy = (surf_h + 2 * kMargin <= vh) ? (vh - surf_h) / 2 : (kMargin - scroll_y);
    }

    bool page_rect_in_renderer(int pidx, int &rx, int &ry, int &rw, int &rh) const
    {
        int ox = 0, oy = 0;
        page_origin(ox, oy);
        if (pidx == page_idx && left_w > 0 && left_h > 0) {
            rx = ox;
            ry = oy + (surf_h - left_h) / 2;
            rw = left_w;
            rh = left_h;
            return true;
        }
        if (pidx == right_page_idx && right_page_idx >= 0 && right_w > 0 && right_h > 0) {
            rx = ox + left_w + kSpreadGap;
            ry = oy + (surf_h - right_h) / 2;
            rw = right_w;
            rh = right_h;
            return true;
        }
        return false;
    }

    int page_at_renderer(int rx, int ry) const
    {
        int px = 0, py = 0, pw = 0, ph = 0;
        if (page_rect_in_renderer(page_idx, px, py, pw, ph) &&
            rx >= px && rx < px + pw && ry >= py && ry < py + ph)
            return page_idx;
        if (right_page_idx >= 0 &&
            page_rect_in_renderer(right_page_idx, px, py, pw, ph) &&
            rx >= px && rx < px + pw && ry >= py && ry < py + ph)
            return right_page_idx;
        return -1;
    }

    void window_to_renderer(int wx, int wy, int &rx, int &ry) const
    {
        int ww = 1, wh = 1, rw = 1, rh = 1;
        SDL_GetWindowSize(win, &ww, &wh);
        SDL_GetRendererOutputSize(ren, &rw, &rh);
        rx = (ww > 0) ? int(std::lround(double(wx) * double(rw) / double(ww))) : wx;
        ry = (wh > 0) ? int(std::lround(double(wy) * double(rh) / double(wh))) : wy;
    }

    int link_at_window_pos(int wx, int wy) const
    {
        if (toc_open || surf_w <= 0 || surf_h <= 0)
            return -1;
        int rx = 0, ry = 0;
        window_to_renderer(wx, wy, rx, ry);
        const int pidx = page_at_renderer(rx, ry);
        if (pidx < 0)
            return -1;
        const auto &links = (pidx == right_page_idx) ? right_links : page_links;
        if (links.empty())
            return -1;
        int ox = 0, oy = 0, pw = 0, ph = 0;
        if (!page_rect_in_renderer(pidx, ox, oy, pw, ph))
            return -1;
        double px = 0.0, py = 0.0;
        if (!surface_to_pdf_for(pidx, double(rx - ox), double(ry - oy), px, py))
            return -1;
        for (const auto &lnk : links) {
            if (px >= lnk.rect.x1 && px <= lnk.rect.x2 &&
                py >= lnk.rect.y1 && py <= lnk.rect.y2)
                return lnk.page_idx;
        }
        return -1;
    }

    void set_cursor_kind(int kind)
    {
        if (kind == cursor_kind)
            return;
        cursor_kind = kind;
        SDL_Cursor *c = (kind == 1) ? cur_hand
                      : (kind == 2) ? cur_move
                                    : cur_arrow;
        if (c)
            SDL_SetCursor(c);
    }

    void set_hand_cursor(bool on)
    {
        set_cursor_kind(on ? 1 : 0);
    }

    void ensure_page_text(int pidx)
    {
        if (pidx < 0 || pidx >= int(pages.size()))
            return;
        if (page_text_idx == pidx)
            return;
        page_text = render::extract_page_text(doc, pages[size_t(pidx)], fonts);
        page_text_idx = pidx;
    }

    void clear_selection()
    {
        selecting = false;
        sel_dragged = false;
        sel_page_idx = -1;
        sel_anchor_g = -1;
        sel_end_g = -1;
    }

    bool has_selection() const
    {
        return sel_page_idx >= 0 &&
               (sel_page_idx == page_idx || sel_page_idx == right_page_idx) &&
               sel_anchor_g >= 0 && sel_end_g >= 0 &&
               page_text_idx == sel_page_idx && !page_text.glyphs.empty();
    }

    int nearest_glyph_at_renderer(int pidx, int rx, int ry)
    {
        ensure_page_text(pidx);
        if (page_text.glyphs.empty())
            return -1;

        int ox = 0, oy = 0, pw = 0, ph = 0;
        if (!page_rect_in_renderer(pidx, ox, oy, pw, ph))
            return -1;
        const double sx = std::clamp(double(rx - ox), 0.0, double(pw));
        const double sy = std::clamp(double(ry - oy), 0.0, double(ph));
        double px = 0.0, py = 0.0;
        if (!surface_to_pdf_for(pidx, sx, sy, px, py))
            return -1;

        int best = -1;
        double best_score = 1e30;
        for (size_t i = 0; i < page_text.glyphs.size(); ++i) {
            const auto &r = page_text.glyphs[i].rect;
            if (px >= r.x1 && px <= r.x2 && py >= r.y1 && py <= r.y2)
                return int(i);
            const double cx = 0.5 * (r.x1 + r.x2);
            const double cy = 0.5 * (r.y1 + r.y2);
            // Weight vertical distance higher so horizontal drags lock to a line.
            const double score = std::abs(py - cy) * 8.0 + std::abs(px - cx);
            if (score < best_score) {
                best_score = score;
                best = int(i);
            }
        }
        return best;
    }

    void copy_selection()
    {
        if (!has_selection())
            return;
        const int n = int(page_text.glyphs.size());
        const int lo = std::clamp(std::min(sel_anchor_g, sel_end_g), 0, n - 1);
        const int hi = std::clamp(std::max(sel_anchor_g, sel_end_g), 0, n - 1);
        const size_t b0 = page_text.glyphs[size_t(lo)].byte_start;
        const size_t b1 = page_text.glyphs[size_t(hi)].byte_start +
                          page_text.glyphs[size_t(hi)].byte_len;
        if (b0 < b1 && b1 <= page_text.text.size()) {
            const std::string clip = page_text.text.substr(b0, b1 - b0);
            if (SDL_SetClipboardText(clip.c_str()) == 0) {
                status_msg = "copied " + std::to_string(clip.size()) + " bytes";
                dirty_status = true;
            }
        }
    }

    double compute_dpi_for(int pidx) const
    {
        return compute_dpi_for_spread(spread_start(pidx));
    }

    cache_entry_t *cache_find(int pidx, int dpi_x10, int rot)
    {
        for (auto &e : page_cache) {
            if (e.page_idx == pidx && e.dpi_x10 == dpi_x10 && e.rot == rot) {
                e.stamp = ++cache_clock;
                return &e;
            }
        }
        return nullptr;
    }

    void cache_store(int pidx, int dpi_x10, int rot,
                     render::surface_t surf, std::vector< render::link_t > links)
    {
        if (auto *e = cache_find(pidx, dpi_x10, rot)) {
            e->surf = std::move(surf);
            e->links = std::move(links);
            return;
        }
        if (page_cache.size() >= kMaxPageCache) {
            auto oldest = std::min_element(
                page_cache.begin(), page_cache.end(),
                [](const cache_entry_t &a, const cache_entry_t &b) {
                    return a.stamp < b.stamp;
                });
            *oldest = cache_entry_t{ pidx, dpi_x10, rot, std::move(surf),
                                     std::move(links), ++cache_clock };
        } else {
            page_cache.push_back(cache_entry_t{ pidx, dpi_x10, rot, std::move(surf),
                                                std::move(links), ++cache_clock });
        }
    }

    void prefetch_one_neighbor()
    {
        if (toc_open || pages.size() <= 1)
            return;
        const std::array< int, 4 > cands = dual_page
            ? std::array< int, 4 >{ page_idx + 2, page_idx + 3, page_idx - 2, page_idx - 1 }
            : std::array< int, 4 >{ page_idx + 1, page_idx - 1, -1, -1 };
        for (int p : cands) {
            if (p < 0 || p >= int(pages.size()))
                continue;
            const double dpi = compute_dpi_for(p);
            const int dpi_x10 = int(std::lround(dpi * 10.0));
            const int rot = (((pages[size_t(p)].rotate + extra_rotate) % 360) + 360) % 360;
            if (cache_find(p, dpi_x10, rot))
                continue;
            render::options_t opts;
            opts.dpi          = dpi;
            opts.extra_rotate = extra_rotate;
            opts.verbose      = false;
            auto surf  = render::render_page(doc, pages[size_t(p)], opts, &fonts, nullptr);
            auto links = render::extract_page_links(doc, pages[size_t(p)], pages);
            cache_store(p, dpi_x10, rot, std::move(surf), std::move(links));
            return; // one neighbor per idle tick
        }
    }

    void scroll_to_rect(int pidx, const model::rect_t &r)
    {
        double sx = 0.0, sy = 0.0;
        if (!pdf_to_surface_for(pidx, 0.5 * (r.x1 + r.x2), 0.5 * (r.y1 + r.y2), sx, sy))
            return;
        const double off_x = (pidx == right_page_idx) ? double(left_w + kSpreadGap) : 0.0;
        const int ph = (pidx == right_page_idx) ? right_h : left_h;
        const double off_y = double((surf_h - ph) / 2);
        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        scroll_x = int(std::lround(off_x + sx)) + kMargin - vw / 2;
        scroll_y = int(std::lround(off_y + sy)) + kMargin - vh / 2;
        clamp_scroll();
    }

    void record_jump(int from_page)
    {
        const size_t keep = (jump_pos >= 0) ? size_t(jump_pos + 1) : 0u;
        if (keep < jump_hist.size())
            jump_hist.resize(keep);
        if (jump_hist.empty() || jump_hist.back() != from_page) {
            jump_hist.push_back(from_page);
            if (jump_hist.size() > 128)
                jump_hist.erase(jump_hist.begin());
        }
        jump_pos = int(jump_hist.size()) - 1;
    }

    void jump_back()
    {
        if (jump_hist.empty() || jump_pos < 0)
            return;
        if (jump_pos == int(jump_hist.size()) - 1 && jump_hist.back() != page_idx)
            jump_hist.push_back(page_idx);
        const int target = jump_hist[size_t(jump_pos)];
        --jump_pos;
        goto_page(target);
    }

    void jump_forward()
    {
        if (jump_hist.empty() || jump_pos + 2 >= int(jump_hist.size()))
            return;
        jump_pos += 2;
        const int target = jump_hist[size_t(jump_pos)];
        --jump_pos;
        goto_page(target);
    }

    void load_page_slot(int pidx, double dpi, SDL_Texture *&tex,
                        int &out_w, int &out_h,
                        std::vector< render::link_t > &out_links)
    {
        if (tex) {
            SDL_DestroyTexture(tex);
            tex = nullptr;
        }
        out_w = out_h = 0;
        out_links.clear();
        if (pidx < 0 || pidx >= int(pages.size()))
            return;

        render::options_t opts;
        opts.dpi          = dpi;
        opts.extra_rotate = extra_rotate;
        opts.verbose      = verbose;

        std::vector< render::highlight_t > hls;
        for (size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].page_idx != pidx)
                continue;
            const bool active = (int(i) == hit_idx);
            for (const auto &r : hits[i].rects)
                hls.push_back(render::highlight_t{ r, active });
        }

        const int dpi_x10 = int(std::lround(dpi * 10.0));
        const int rot = (((pages[size_t(pidx)].rotate + extra_rotate) % 360) + 360) % 360;

        render::surface_t local_surf;
        const render::surface_t *surf_ptr = nullptr;

        if (hls.empty()) {
            if (auto *ce = cache_find(pidx, dpi_x10, rot)) {
                surf_ptr  = &ce->surf;
                out_links = ce->links;
            } else {
                auto s = render::render_page(
                    doc, pages[size_t(pidx)], opts, &fonts, nullptr);
                out_links = render::extract_page_links(doc, pages[size_t(pidx)], pages);
                cache_store(pidx, dpi_x10, rot, std::move(s), out_links);
                if (auto *stored = cache_find(pidx, dpi_x10, rot))
                    surf_ptr = &stored->surf;
            }
        } else {
            local_surf = render::render_page(
                doc, pages[size_t(pidx)], opts, &fonts, &hls);
            out_links = render::extract_page_links(doc, pages[size_t(pidx)], pages);
            surf_ptr = &local_surf;
        }

        if (surf_ptr && !surf_ptr->empty()) {
            tex = SDL_CreateTexture(
                ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC,
                surf_ptr->width, surf_ptr->height);
            if (tex)
                SDL_UpdateTexture(tex, nullptr, surf_ptr->pixels.data(),
                                  surf_ptr->stride);
            out_w = surf_ptr->width;
            out_h = surf_ptr->height;
        }
    }

    void rebuild_page()
    {
        page_idx = spread_start(page_idx);
        right_page_idx = (dual_page && page_idx + 1 < int(pages.size()))
                             ? (page_idx + 1) : -1;
        cur_dpi = compute_dpi();

        load_page_slot(page_idx, cur_dpi, page_tex, left_w, left_h, page_links);
        load_page_slot(right_page_idx, cur_dpi, right_tex, right_w, right_h, right_links);

        surf_w = (right_tex && right_w > 0) ? (left_w + kSpreadGap + right_w) : left_w;
        surf_h = std::max(left_h, right_h);

        if (sel_page_idx != page_idx && sel_page_idx != right_page_idx)
            clear_selection();

        if (pending_focus_rect) {
            const int fp = (pending_focus_page >= 0) ? pending_focus_page : page_idx;
            scroll_to_rect(fp, *pending_focus_rect);
            pending_focus_rect.reset();
            pending_focus_page = -1;
            pending_scroll_bottom = false;
        } else if (pending_scroll_bottom) {
            int vw = 1, vh = 1;
            viewport_size(vw, vh);
            scroll_y = std::max(0, surf_h + 2 * kMargin - vh);
            pending_scroll_bottom = false;
        }

        clamp_scroll();
        dirty_page = false;
        dirty_status = true;
    }

    static constexpr int kTocHeaderH = 28;
    static constexpr int kTocRowH    = 22;

    int toc_visible_rows() const
    {
        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        return std::max(1, (vh - kTocHeaderH - 8) / kTocRowH);
    }

    void clamp_toc()
    {
        if (outline.empty()) {
            toc_sel = toc_scroll = 0;
            return;
        }
        toc_sel = std::clamp(toc_sel, 0, int(outline.size()) - 1);
        const int vis = toc_visible_rows();
        if (toc_sel < toc_scroll)
            toc_scroll = toc_sel;
        else if (toc_sel >= toc_scroll + vis)
            toc_scroll = toc_sel - vis + 1;
        const int max_scroll = std::max(0, int(outline.size()) - vis);
        toc_scroll = std::clamp(toc_scroll, 0, max_scroll);
    }

    void toggle_toc()
    {
        if (toc_open) {
            toc_open = false;
            dirty_status = true;
            return;
        }
        if (!outline_loaded) {
            outline = render::extract_outline(doc, pages);
            outline_loaded = true;
        }
        if (outline.empty()) {
            status_msg = "no document outline";
            dirty_status = true;
            return;
        }

        // Pre-select the last outline entry at or before the current page.
        toc_sel = 0;
        for (size_t i = 0; i < outline.size(); ++i) {
            if (outline[i].page_idx >= 0 && outline[i].page_idx <= page_idx)
                toc_sel = int(i);
        }
        toc_open = true;
        set_hand_cursor(false);
        clamp_toc();
        dirty_toc = true;
        dirty_status = true;
    }

    void rebuild_toc()
    {
        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        toc_w = std::clamp(int(vw * 0.62), 260, std::min(vw, 680));
        toc_h = vh;
        clamp_toc();

        std::vector< uint32_t > buf(size_t(toc_w) * size_t(toc_h), 0xf018181cu);
        cairo_surface_t *cs = cairo_image_surface_create_for_data(
            reinterpret_cast< unsigned char * >(buf.data()),
            CAIRO_FORMAT_ARGB32, toc_w, toc_h, toc_w * 4);
        cairo_t *cr = cairo_create(cs);

        // Right border line.
        cairo_set_source_rgb(cr, 0.30, 0.30, 0.34);
        cairo_rectangle(cr, toc_w - 1, 0, 1, toc_h);
        cairo_fill(cr);

        // Header strip.
        cairo_set_source_rgb(cr, 0.14, 0.14, 0.17);
        cairo_rectangle(cr, 0, 0, toc_w - 1, kTocHeaderH);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 0.28, 0.28, 0.32);
        cairo_rectangle(cr, 0, kTocHeaderH - 1, toc_w - 1, 1);
        cairo_fill(cr);

        cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 13.0);
        cairo_set_source_rgb(cr, 0.90, 0.90, 0.94);
        char hdr[128];
        std::snprintf(hdr, sizeof hdr,
                      "Outline (%zu)  [j/k move, Enter jump, Tab/Esc close]",
                      outline.size());
        cairo_move_to(cr, 10.0, 19.0);
        cairo_show_text(cr, hdr);

        cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 13.0);

        const int vis = toc_visible_rows();
        const int end = std::min(int(outline.size()), toc_scroll + vis);
        for (int i = toc_scroll; i < end; ++i) {
            const int row = i - toc_scroll;
            const int y = kTocHeaderH + 4 + row * kTocRowH;
            const auto &it = outline[size_t(i)];

            if (i == toc_sel) {
                cairo_set_source_rgb(cr, 0.24, 0.36, 0.56);
                cairo_rectangle(cr, 4, y, toc_w - 9, kTocRowH);
                cairo_fill(cr);
            }

            char pg[24] = "";
            if (it.page_idx >= 0)
                std::snprintf(pg, sizeof pg, "%d", it.page_idx + 1);
            cairo_text_extents_t pext{};
            cairo_text_extents(cr, pg, &pext);
            const double pg_x = double(toc_w) - pext.width - 14.0;

            const double indent = 12.0 + double(std::min(it.depth, 8)) * 14.0;
            const double max_title_w = std::max(40.0, pg_x - indent - 12.0);

            // Clip title cleanly so it never collides with page number.
            cairo_save(cr);
            cairo_rectangle(cr, indent, y, max_title_w, kTocRowH);
            cairo_clip(cr);
            cairo_set_source_rgb(cr,
                                 (i == toc_sel) ? 1.0 : 0.85,
                                 (i == toc_sel) ? 1.0 : 0.85,
                                 (i == toc_sel) ? 1.0 : 0.88);
            cairo_move_to(cr, indent, double(y) + 15.0);
            cairo_show_text(cr, it.title.c_str());
            cairo_restore(cr);

            if (pg[0]) {
                cairo_set_source_rgb(cr,
                                     (i == toc_sel) ? 0.95 : 0.58,
                                     (i == toc_sel) ? 0.95 : 0.60,
                                     (i == toc_sel) ? 1.00 : 0.66);
                cairo_move_to(cr, pg_x, double(y) + 15.0);
                cairo_show_text(cr, pg);
            }
        }

        cairo_destroy(cr);
        cairo_surface_flush(cs);
        cairo_surface_destroy(cs);

        if (toc_tex)
            SDL_DestroyTexture(toc_tex);
        toc_tex = SDL_CreateTexture(
            ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, toc_w, toc_h);
        if (toc_tex) {
            SDL_SetTextureBlendMode(toc_tex, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(toc_tex, nullptr, buf.data(), toc_w * 4);
        }
        dirty_toc = false;
    }

    void handle_toc_key(const SDL_Keysym &ks)
    {
        const bool shift = (ks.mod & KMOD_SHIFT) != 0;
        const bool ctrl  = (ks.mod & KMOD_CTRL) != 0;
        const int vis = toc_visible_rows();

        if (ctrl && ks.sym == SDLK_c) {
            running = false;
            return;
        }
        if (ctrl && ks.sym == SDLK_d) {
            toc_sel += std::max(1, vis / 2);
            clamp_toc();
            dirty_toc = true;
            return;
        }
        if (ctrl && ks.sym == SDLK_u) {
            toc_sel -= std::max(1, vis / 2);
            clamp_toc();
            dirty_toc = true;
            return;
        }

        switch (ks.sym) {
        case SDLK_TAB:
        case SDLK_ESCAPE:
        case SDLK_q:
            toc_open = false;
            dirty_status = true;
            break;
        case SDLK_j:
        case SDLK_DOWN:
            ++toc_sel;
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_k:
        case SDLK_UP:
            --toc_sel;
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_PAGEDOWN:
        case SDLK_SPACE:
            toc_sel += vis;
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_PAGEUP:
        case SDLK_BACKSPACE:
            toc_sel -= vis;
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_HOME:
            toc_sel = 0;
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_END:
            toc_sel = int(outline.size()) - 1;
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_g:
            if (shift) {
                toc_sel = int(outline.size()) - 1;
                pending_g = false;
            } else if (pending_g) {
                toc_sel = 0;
                pending_g = false;
            } else {
                pending_g = true;
                return;
            }
            clamp_toc();
            dirty_toc = true;
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (toc_sel >= 0 && toc_sel < int(outline.size())) {
                const int target = outline[size_t(toc_sel)].page_idx;
                toc_open = false;
                if (target >= 0) {
                    record_jump(page_idx);
                    goto_page(target);
                }
                dirty_status = true;
            }
            break;
        default:
            break;
        }
        pending_g = false;
    }

    void rebuild_status()
    {
        int rw = 1, rh = 1;
        SDL_GetRendererOutputSize(ren, &rw, &rh);

        std::vector< uint32_t > buf(size_t(rw) * kStatusHeight, 0xff181818u);
        cairo_surface_t *cs = cairo_image_surface_create_for_data(
            reinterpret_cast< unsigned char * >(buf.data()),
            CAIRO_FORMAT_ARGB32, rw, kStatusHeight, rw * 4);
        cairo_t *cr = cairo_create(cs);

        // Top separator hairline.
        cairo_set_source_rgb(cr, 0.25, 0.25, 0.25);
        cairo_rectangle(cr, 0, 0, rw, 1);
        cairo_fill(cr);

        cairo_select_font_face(cr, "monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 13.0);
        cairo_set_source_rgb(cr, 0.86, 0.86, 0.86);

        std::string left;
        if (mode == input_mode_t::command) {
            left = ":" + prompt_buf + "_";
        } else if (mode == input_mode_t::search_fwd) {
            left = "/" + prompt_buf + "_";
        } else if (mode == input_mode_t::search_bwd) {
            left = "?" + prompt_buf + "_";
        } else if (!status_msg.empty()) {
            left = status_msg;
        } else {
            left = filename;
            if (!count_buf.empty())
                left += "   " + count_buf;
        }

        cairo_move_to(cr, 10.0, 17.0);
        cairo_show_text(cr, left.c_str());

        const int pct = int(std::lround(cur_dpi / 72.0 * 100.0));
        const char *mode_tag =
            (fit == fit_mode_t::page)  ? "fit-page" :
            (fit == fit_mode_t::width) ? "fit-width" : "manual";
        const int rot = (((pages[size_t(page_idx)].rotate + extra_rotate) % 360) + 360) % 360;

        char right[128];
        if (dual_page && right_page_idx >= 0) {
            std::snprintf(right, sizeof right, "[%d-%d/%zu]  %d%% (%s, 2-up)  rot:%d",
                          page_idx + 1, right_page_idx + 1, pages.size(),
                          pct, mode_tag, rot);
        } else if (dual_page) {
            std::snprintf(right, sizeof right, "[%d/%zu]  %d%% (%s, 2-up)  rot:%d",
                          page_idx + 1, pages.size(), pct, mode_tag, rot);
        } else {
            std::snprintf(right, sizeof right, "[%d/%zu]  %d%% (%s)  rot:%d",
                          page_idx + 1, pages.size(), pct, mode_tag, rot);
        }

        cairo_text_extents_t ext;
        cairo_text_extents(cr, right, &ext);
        cairo_move_to(cr, std::max(10.0, double(rw) - ext.width - 12.0), 17.0);
        cairo_show_text(cr, right);

        cairo_destroy(cr);
        cairo_surface_flush(cs);
        cairo_surface_destroy(cs);

        if (status_tex)
            SDL_DestroyTexture(status_tex);
        status_tex = SDL_CreateTexture(
            ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC,
            rw, kStatusHeight);
        if (status_tex)
            SDL_UpdateTexture(status_tex, nullptr, buf.data(), rw * 4);

        dirty_status = false;
    }

    void draw()
    {
        if (dirty_page)
            rebuild_page();
        if (toc_open && dirty_toc)
            rebuild_toc();
        if (dirty_status)
            rebuild_status();

        int rw = 1, rh = 1;
        SDL_GetRendererOutputSize(ren, &rw, &rh);

        // Matte background.
        SDL_SetRenderDrawColor(ren, 0x24, 0x24, 0x24, 0xff);
        SDL_RenderClear(ren);

        auto draw_slot = [&](SDL_Texture *tex, int pidx) {
            int px = 0, py = 0, pw = 0, ph = 0;
            if (!tex || !page_rect_in_renderer(pidx, px, py, pw, ph))
                return;
            SDL_Rect dst{ px, py, pw, ph };
            SDL_RenderCopy(ren, tex, nullptr, &dst);

            SDL_SetRenderDrawColor(ren, 0x10, 0x10, 0x10, 0xff);
            SDL_Rect border{ px - 1, py - 1, pw + 2, ph + 2 };
            SDL_RenderDrawRect(ren, &border);
        };

        draw_slot(page_tex, page_idx);
        draw_slot(right_tex, right_page_idx);

        // Live translucent blue overlay for selected glyphs on the active page.
        if (has_selection()) {
            int px = 0, py = 0, pw = 0, ph = 0;
            if (page_rect_in_renderer(sel_page_idx, px, py, pw, ph)) {
                const int n = int(page_text.glyphs.size());
                const int lo = std::clamp(std::min(sel_anchor_g, sel_end_g), 0, n - 1);
                const int hi = std::clamp(std::max(sel_anchor_g, sel_end_g), 0, n - 1);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0x33, 0x8c, 0xff, 0x55);
                for (int i = lo; i <= hi; ++i) {
                    const auto &r = page_text.glyphs[size_t(i)].rect;
                    double sx1 = 0, sy1 = 0, sx2 = 0, sy2 = 0;
                    if (!pdf_to_surface_for(sel_page_idx, r.x1, r.y1, sx1, sy1) ||
                        !pdf_to_surface_for(sel_page_idx, r.x2, r.y2, sx2, sy2))
                        continue;
                    const int rx1 = px + int(std::floor(std::min(sx1, sx2)));
                    const int ry1 = py + int(std::floor(std::min(sy1, sy2)));
                    const int rx2 = px + int(std::ceil(std::max(sx1, sx2)));
                    const int ry2 = py + int(std::ceil(std::max(sy1, sy2)));
                    SDL_Rect sr{ rx1, ry1, std::max(1, rx2 - rx1), std::max(1, ry2 - ry1) };
                    SDL_RenderFillRect(ren, &sr);
                }
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
            }
        }

        if (toc_open && toc_tex && toc_w > 0 && toc_h > 0) {
            SDL_Rect tdst{ 0, 0, toc_w, toc_h };
            SDL_RenderCopy(ren, toc_tex, nullptr, &tdst);
        }

        if (status_tex) {
            SDL_Rect sdst{ 0, rh - kStatusHeight, rw, kStatusHeight };
            SDL_RenderCopy(ren, status_tex, nullptr, &sdst);
        }

        SDL_RenderPresent(ren);
    }

    void goto_page(int idx, bool at_bottom = false)
    {
        const int clamped = spread_start(idx);
        if (clamped == page_idx && !dirty_page)
            return;

        page_idx = clamped;
        dirty_page = true;
        scroll_x = 0;
        scroll_y = at_bottom ? estimated_max_y() : 0;
        pending_scroll_bottom = at_bottom;
        status_msg.clear();
        dirty_status = true;
    }

    void pan_vertical(int dy)
    {
        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        const int max_y = dirty_page ? estimated_max_y()
                                     : std::max(0, surf_h + 2 * kMargin - vh);

        const int step = spread_step();
        if (dy > 0 && scroll_y >= max_y && page_idx + step < int(pages.size())) {
            goto_page(page_idx + step, false);
            return;
        }
        if (dy < 0 && scroll_y <= 0 && page_idx > 0) {
            goto_page(page_idx - step, true);
            return;
        }
        pending_scroll_bottom = false;
        scroll_y = std::clamp(scroll_y + dy, 0, max_y);
    }

    void zoom_by(double factor)
    {
        fit = fit_mode_t::manual;
        manual_dpi = std::clamp(cur_dpi * factor, 18.0, 600.0);
        dirty_page = true;
    }

    void enter_prompt(input_mode_t m)
    {
        mode = m;
        prompt_buf.clear();
        status_msg.clear();
        count_buf.clear();
        pending_g = false;
        SDL_StartTextInput();
        dirty_status = true;
    }

    void leave_prompt()
    {
        mode = input_mode_t::normal;
        prompt_buf.clear();
        SDL_StopTextInput();
        dirty_status = true;
    }

    void focus_hit(int idx)
    {
        if (hits.empty() || idx < 0 || idx >= int(hits.size()))
            return;

        hit_idx = idx;
        const int target_page = hits[size_t(hit_idx)].page_idx;
        const int target_spread = spread_start(target_page);
        if (target_spread != page_idx) {
            record_jump(page_idx);
            page_idx = target_spread;
            scroll_x = 0;
            scroll_y = 0;
            pending_scroll_bottom = false;
        }
        if (!hits[size_t(hit_idx)].rects.empty()) {
            pending_focus_page = target_page;
            pending_focus_rect = hits[size_t(hit_idx)].rects[0];
        }
        dirty_page = true;
        status_msg = std::string(search_backward ? "?" : "/") + search_query +
                     "  [" + std::to_string(hit_idx + 1) + "/" +
                     std::to_string(hits.size()) + "]";
        dirty_status = true;
    }

    void run_search(const std::string &q, bool backward)
    {
        search_query    = q;
        search_backward = backward;
        hits            = render::search_document(doc, pages, fonts, q);

        if (hits.empty()) {
            hit_idx = -1;
            status_msg = "pattern not found: " + q;
            dirty_page = true;
            dirty_status = true;
            return;
        }

        int chosen = 0;
        if (!backward) {
            for (size_t i = 0; i < hits.size(); ++i) {
                if (hits[i].page_idx >= page_idx) {
                    chosen = int(i);
                    break;
                }
            }
        } else {
            chosen = int(hits.size()) - 1;
            for (int i = int(hits.size()) - 1; i >= 0; --i) {
                if (hits[size_t(i)].page_idx <= page_idx) {
                    chosen = i;
                    break;
                }
            }
        }

        focus_hit(chosen);
    }

    void step_hit(int delta)
    {
        if (hits.empty()) {
            if (!search_query.empty())
                status_msg = "pattern not found: " + search_query;
            dirty_status = true;
            return;
        }
        const int dir = search_backward ? -delta : delta;
        const int n = int(hits.size());
        const int next = ((hit_idx + dir) % n + n) % n;
        focus_hit(next);
    }

    void exec_prompt()
    {
        const std::string cmd = prompt_buf;
        const input_mode_t prev = mode;
        leave_prompt();

        if (prev == input_mode_t::command) {
            if (cmd == "q" || cmd == "quit") {
                running = false;
            } else if (!cmd.empty() && std::isdigit(static_cast< unsigned char >(cmd[0]))) {
                const int target = std::atoi(cmd.c_str());
                if (target >= 1 && target <= int(pages.size())) {
                    record_jump(page_idx);
                    goto_page(target - 1);
                } else {
                    status_msg = "page out of range: " + cmd;
                    dirty_status = true;
                }
            } else if (!cmd.empty()) {
                status_msg = "unknown command: :" + cmd;
                dirty_status = true;
            }
        } else if (prev == input_mode_t::search_fwd ||
                   prev == input_mode_t::search_bwd) {
            if (!cmd.empty())
                run_search(cmd, prev == input_mode_t::search_bwd);
        }
    }

    void handle_prompt_key(const SDL_Keysym &ks)
    {
        if (ks.sym == SDLK_ESCAPE) {
            leave_prompt();
        } else if (ks.sym == SDLK_RETURN || ks.sym == SDLK_KP_ENTER) {
            exec_prompt();
        } else if (ks.sym == SDLK_BACKSPACE) {
            if (!prompt_buf.empty()) {
                prompt_buf.pop_back();
                dirty_status = true;
            } else {
                leave_prompt();
            }
        }
    }

    void handle_normal_key(const SDL_Keysym &ks)
    {
        const bool shift = (ks.mod & KMOD_SHIFT) != 0;
        const bool ctrl  = (ks.mod & KMOD_CTRL) != 0;

        if (ctrl && ks.sym == SDLK_c) {
            running = false;
            return;
        }
        if (ctrl && ks.sym == SDLK_d) {
            int vw = 1, vh = 1;
            viewport_size(vw, vh);
            pan_vertical(std::max(64, vh / 2));
            return;
        }
        if (ctrl && ks.sym == SDLK_u) {
            int vw = 1, vh = 1;
            viewport_size(vw, vh);
            pan_vertical(-std::max(64, vh / 2));
            return;
        }
        if (ctrl && ks.sym == SDLK_o) {
            jump_back();
            return;
        }
        if (ctrl && ks.sym == SDLK_i) {
            jump_forward();
            return;
        }

        // Numeric prefix for <N>G jump.
        if (!shift && !ctrl && ks.sym >= SDLK_0 && ks.sym <= SDLK_9 &&
            !(ks.sym == SDLK_0 && count_buf.empty())) {
            if (count_buf.size() < 6) {
                count_buf.push_back(char('0' + (ks.sym - SDLK_0)));
                dirty_status = true;
            }
            pending_g = false;
            return;
        }

        const int step = 64;

        switch (ks.sym) {
        case SDLK_q:
            running = false;
            break;

        case SDLK_TAB:
            toggle_toc();
            break;

        case SDLK_ESCAPE:
            if (has_selection()) {
                clear_selection();
                status_msg.clear();
                dirty_status = true;
            } else if (!hits.empty()) {
                hits.clear();
                hit_idx = -1;
                search_query.clear();
                status_msg.clear();
                dirty_page = true;
                dirty_status = true;
            } else if (!count_buf.empty() || !status_msg.empty() || pending_g) {
                count_buf.clear();
                status_msg.clear();
                pending_g = false;
                dirty_status = true;
            } else {
                running = false;
            }
            break;

        case SDLK_n:
            step_hit(shift ? -1 : 1);
            break;

        case SDLK_SEMICOLON:
            if (shift)
                enter_prompt(input_mode_t::command);
            break;

        case SDLK_COLON:
            enter_prompt(input_mode_t::command);
            break;

        case SDLK_SLASH:
            enter_prompt(shift ? input_mode_t::search_bwd
                               : input_mode_t::search_fwd);
            break;

        case SDLK_QUESTION:
            enter_prompt(input_mode_t::search_bwd);
            break;

        case SDLK_SPACE:
        case SDLK_PAGEDOWN:
        case SDLK_RIGHT:
            goto_page(page_idx + spread_step());
            break;

        case SDLK_BACKSPACE:
        case SDLK_PAGEUP:
        case SDLK_LEFT:
            goto_page(page_idx - spread_step());
            break;

        case SDLK_j:
            if (shift)
                goto_page(page_idx + spread_step());
            else
                pan_vertical(step);
            break;

        case SDLK_k:
            if (shift)
                goto_page(page_idx - spread_step());
            else
                pan_vertical(-step);
            break;

        case SDLK_DOWN:
            pan_vertical(step);
            break;

        case SDLK_UP:
            pan_vertical(-step);
            break;

        case SDLK_h:
            scroll_x -= step;
            clamp_scroll();
            break;

        case SDLK_l:
            scroll_x += step;
            clamp_scroll();
            break;

        case SDLK_g:
            if (shift) {
                record_jump(page_idx);
                if (!count_buf.empty()) {
                    const int n = std::atoi(count_buf.c_str());
                    count_buf.clear();
                    goto_page(n - 1);
                } else {
                    goto_page(int(pages.size()) - 1);
                }
                pending_g = false;
            } else if (pending_g) {
                pending_g = false;
                count_buf.clear();
                record_jump(page_idx);
                goto_page(0);
            } else {
                pending_g = true;
            }
            return;

        case SDLK_HOME:
            record_jump(page_idx);
            goto_page(0);
            break;

        case SDLK_END:
            record_jump(page_idx);
            goto_page(int(pages.size()) - 1);
            break;

        case SDLK_PLUS:
        case SDLK_KP_PLUS:
        case SDLK_EQUALS:
            zoom_by(1.2);
            break;

        case SDLK_MINUS:
        case SDLK_KP_MINUS:
            zoom_by(1.0 / 1.2);
            break;

        case SDLK_0:
            fit = fit_mode_t::manual;
            manual_dpi = 72.0;
            dirty_page = true;
            break;

        case SDLK_a:
            fit = fit_mode_t::page;
            dirty_page = true;
            break;

        case SDLK_s:
            fit = fit_mode_t::width;
            dirty_page = true;
            break;

        case SDLK_d:
            dual_page = !dual_page;
            if (dual_page)
                page_idx = spread_start(page_idx);
            dirty_page = true;
            dirty_status = true;
            break;

        case SDLK_y:
            copy_selection();
            break;

        case SDLK_r:
            extra_rotate = (extra_rotate + (shift ? 270 : 90)) % 360;
            dirty_page = true;
            break;

        default:
            break;
        }

        pending_g = false;
        if (!count_buf.empty()) {
            count_buf.clear();
            dirty_status = true;
        }
    }

    void run()
    {
        draw();

        SDL_Event ev;
        while (running && SDL_WaitEvent(&ev)) {
            do {
                switch (ev.type) {
                case SDL_QUIT:
                    running = false;
                    break;

                case SDL_WINDOWEVENT:
                    if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                        ev.window.event == SDL_WINDOWEVENT_RESIZED) {
                        if (fit != fit_mode_t::manual)
                            dirty_page = true;
                        else
                            clamp_scroll();
                        if (toc_open)
                            dirty_toc = true;
                        dirty_status = true;
                    }
                    break;

                case SDL_KEYDOWN:
                    if (toc_open)
                        handle_toc_key(ev.key.keysym);
                    else if (mode == input_mode_t::normal)
                        handle_normal_key(ev.key.keysym);
                    else
                        handle_prompt_key(ev.key.keysym);
                    break;

                case SDL_TEXTINPUT:
                    if (!toc_open && mode != input_mode_t::normal) {
                        prompt_buf += ev.text.text;
                        dirty_status = true;
                    }
                    break;

                case SDL_MOUSEMOTION: {
                    int rx = 0, ry = 0;
                    window_to_renderer(ev.motion.x, ev.motion.y, rx, ry);
                    if (panning) {
                        scroll_x -= (rx - pan_last_rx);
                        scroll_y -= (ry - pan_last_ry);
                        clamp_scroll();
                        pan_last_rx = rx;
                        pan_last_ry = ry;
                    } else if (selecting) {
                        if (!sel_dragged &&
                            (std::abs(rx - sel_down_rx) >= 4 ||
                             std::abs(ry - sel_down_ry) >= 4)) {
                            sel_dragged = true;
                            sel_page_idx = page_at_renderer(sel_down_rx, sel_down_ry);
                            if (sel_page_idx >= 0)
                                sel_anchor_g = nearest_glyph_at_renderer(
                                    sel_page_idx, sel_down_rx, sel_down_ry);
                        }
                        if (sel_dragged && sel_page_idx >= 0 && sel_anchor_g >= 0) {
                            const int g = nearest_glyph_at_renderer(sel_page_idx, rx, ry);
                            if (g >= 0)
                                sel_end_g = g;
                        }
                    } else {
                        set_hand_cursor(link_at_window_pos(ev.motion.x, ev.motion.y) >= 0);
                    }
                } break;

                case SDL_MOUSEBUTTONDOWN: {
                    int rx = 0, ry = 0;
                    window_to_renderer(ev.button.x, ev.button.y, rx, ry);
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        if (toc_open) {
                            if (rx >= toc_w) {
                                toc_open = false;
                                dirty_status = true;
                            } else if (ry >= kTocHeaderH + 4) {
                                const int idx = toc_scroll + (ry - kTocHeaderH - 4) / kTocRowH;
                                if (idx >= 0 && idx < int(outline.size())) {
                                    toc_sel = idx;
                                    const int target = outline[size_t(idx)].page_idx;
                                    toc_open = false;
                                    if (target >= 0) {
                                        record_jump(page_idx);
                                        goto_page(target);
                                    }
                                    dirty_status = true;
                                }
                            }
                        } else {
                            clear_selection();
                            selecting = true;
                            sel_dragged = false;
                            sel_down_rx = rx;
                            sel_down_ry = ry;
                        }
                    } else if (!toc_open &&
                               (ev.button.button == SDL_BUTTON_MIDDLE ||
                                ev.button.button == SDL_BUTTON_RIGHT)) {
                        panning = true;
                        pan_last_rx = rx;
                        pan_last_ry = ry;
                        set_cursor_kind(2);
                    }
                } break;

                case SDL_MOUSEBUTTONUP:
                    if (ev.button.button == SDL_BUTTON_LEFT && selecting) {
                        const bool dragged = sel_dragged;
                        selecting = false;
                        if (dragged && has_selection()) {
                            copy_selection();
                        } else {
                            clear_selection();
                            const int target = link_at_window_pos(ev.button.x, ev.button.y);
                            if (target >= 0) {
                                record_jump(page_idx);
                                goto_page(target);
                                set_hand_cursor(false);
                            }
                        }
                    } else if ((ev.button.button == SDL_BUTTON_MIDDLE ||
                                ev.button.button == SDL_BUTTON_RIGHT) && panning) {
                        panning = false;
                        set_cursor_kind(
                            link_at_window_pos(ev.button.x, ev.button.y) >= 0 ? 1 : 0);
                    }
                    break;

                case SDL_MOUSEWHEEL: {
                    if (toc_open) {
                        toc_sel -= ev.wheel.y * 3;
                        clamp_toc();
                        dirty_toc = true;
                    } else {
                        const bool ctrl = (SDL_GetModState() & KMOD_CTRL) != 0;
                        if (ctrl) {
                            if (ev.wheel.y > 0) zoom_by(1.15);
                            else if (ev.wheel.y < 0) zoom_by(1.0 / 1.15);
                        } else {
                            pan_vertical(-ev.wheel.y * 48);
                        }
                    }
                } break;

                default:
                    break;
                }
            } while (running && SDL_PollEvent(&ev));

            if (running) {
                draw();
                // While idle, prefetch one adjacent page into the LRU cache.
                if (!SDL_PollEvent(nullptr))
                    prefetch_one_neighbor();
            }
        }
    }
};

} // namespace

int main(int argc, char **argv)
{
    bool verbose = false;
    const char *path = nullptr;
    int initial_page = 1;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-V") == 0 || std::strcmp(argv[i], "--version") == 0) {
            std::printf("ypdf %s\n", YPDF_VERSION_STRING);
            return 0;
        } else if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            std::printf("usage: ypdf [-v] [-V|--version] <file.pdf> [page]\n");
            return 0;
        } else if (std::strcmp(argv[i], "-v") == 0) {
            verbose = true;
        } else if (!path) {
            path = argv[i];
        } else {
            initial_page = std::atoi(argv[i]);
        }
    }

    if (!path || initial_page < 1) {
        std::fprintf(stderr, "usage: ypdf [-v] [-V|--version] <file.pdf> [page]\n");
        return 2;
    }

    try {
        io::mapped_file_source src(path);

        auto doc = model::load(src.data(), src.data() + src.size());
        if (!doc) {
            std::fprintf(stderr, "ypdf: %s: unable to load PDF\n", path);
            return 1;
        }

        auto ps = model::pages(*doc);
        if (ps.empty()) {
            std::fprintf(stderr, "ypdf: %s: no pages found\n", path);
            return 1;
        }

        const int idx = std::clamp(initial_page - 1, 0, int(ps.size()) - 1);
        viewer_t app(*doc, std::move(ps), basename_of(path), idx, verbose);
        if (!app.init())
            return 1;

        app.run();
        SDL_Quit();
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "ypdf: %s\n", e.what());
        return 2;
    }
}
