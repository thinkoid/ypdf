// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-view: bare-bones, keyboard-driven PDF reader (SDL2 + Cairo).
//
//     ypdf-view [-v] <file.pdf> [page]
//
// Keys (zathura / vim style):
//   j/k/h/l, arrows, wheel : pan (j/k step pages at top/bottom edge)
//   Space/PgDn/J           : next page
//   Backspace/PgUp/K       : previous page
//   gg / G / <N>G          : first / last / page N
//   a / s / + / - / 0      : fit-page / fit-width / zoom in / out / 100%
//   r / R                  : rotate +90 / -90 degrees
//   :                      : command bar (:N jump to page, :q quit)
//   / / ? / n / N          : vim forward/backward search & next/prev match
//   q / Esc                : quit (Esc cancels prompt or clears search first)
//

#include "render.hh"

#include <boost/iostreams/device/mapped_file.hpp>

#include <SDL.h>
#include <cairo/cairo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace io     = boost::iostreams;
namespace model  = ypdf::model;
namespace render = ypdf::render;

namespace {

constexpr int kStatusHeight = 24;
constexpr int kMargin       = 12;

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
    SDL_Texture  *status_tex = nullptr;

    int page_idx     = 0;
    int extra_rotate = 0;
    fit_mode_t fit   = fit_mode_t::page;
    double manual_dpi = 150.0;
    double cur_dpi    = 150.0;

    int surf_w = 0, surf_h = 0;
    int scroll_x = 0, scroll_y = 0;
    bool pending_scroll_bottom = false;

    input_mode_t mode = input_mode_t::normal;
    std::string  prompt_buf;
    std::string  status_msg;
    std::string  count_buf;
    bool         pending_g = false;

    std::string                       search_query;
    bool                              search_backward = false;
    std::vector< render::search_hit_t > hits;
    int                               hit_idx = -1;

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
        if (status_tex) SDL_DestroyTexture(status_tex);
        if (ren) SDL_DestroyRenderer(ren);
        if (win) SDL_DestroyWindow(win);
    }

    bool init()
    {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "ypdf-view: SDL_Init: %s\n", SDL_GetError());
            return false;
        }

        const std::string title = "ypdf-view — " + filename;
        win = SDL_CreateWindow(
            title.c_str(), SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
            900, 1000, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
        if (!win) {
            std::fprintf(stderr, "ypdf-view: SDL_CreateWindow: %s\n", SDL_GetError());
            return false;
        }

        ren = SDL_CreateRenderer(
            win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!ren)
            ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        if (!ren) {
            std::fprintf(stderr, "ypdf-view: SDL_CreateRenderer: %s\n", SDL_GetError());
            return false;
        }

        return true;
    }

    void viewport_size(int &vw, int &vh) const
    {
        SDL_GetRendererOutputSize(ren, &vw, &vh);
        vh = std::max(1, vh - kStatusHeight);
    }

    double compute_dpi() const
    {
        if (fit == fit_mode_t::manual)
            return manual_dpi;

        const auto &p = pages[size_t(page_idx)];
        const auto box = model::effective_crop_box(p);
        if (!box)
            return 150.0;

        const int rot = (((p.rotate + extra_rotate) % 360) + 360) % 360;
        const bool swapped = (rot == 90 || rot == 270);
        const double pw = swapped ? (box->y2 - box->y1) : (box->x2 - box->x1);
        const double ph = swapped ? (box->x2 - box->x1) : (box->y2 - box->y1);
        if (pw <= 0.0 || ph <= 0.0)
            return 150.0;

        int vw = 1, vh = 1;
        viewport_size(vw, vh);
        const double avail_w = std::max(64.0, double(vw - 2 * kMargin));
        const double avail_h = std::max(64.0, double(vh - 2 * kMargin));

        const double scale_w = avail_w / pw;
        const double scale_h = avail_h / ph;
        const double scale =
            (fit == fit_mode_t::width) ? scale_w : std::min(scale_w, scale_h);

        return std::clamp(scale * 72.0, 18.0, 600.0);
    }

    int estimated_max_y() const
    {
        const auto &p = pages[size_t(page_idx)];
        const auto box = model::effective_crop_box(p);
        if (!box)
            return 0;

        const int rot = (((p.rotate + extra_rotate) % 360) + 360) % 360;
        const bool swapped = (rot == 90 || rot == 270);
        const double ph = swapped ? (box->x2 - box->x1) : (box->y2 - box->y1);
        if (ph <= 0.0)
            return 0;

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

    void rebuild_page()
    {
        cur_dpi = compute_dpi();

        render::options_t opts;
        opts.dpi          = cur_dpi;
        opts.extra_rotate = extra_rotate;
        opts.verbose      = verbose;

        std::vector< render::highlight_t > hls;
        for (size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].page_idx != page_idx)
                continue;
            const bool active = (int(i) == hit_idx);
            for (const auto &r : hits[i].rects)
                hls.push_back(render::highlight_t{ r, active });
        }

        const auto surf = render::render_page(
            doc, pages[size_t(page_idx)], opts, &fonts,
            hls.empty() ? nullptr : &hls);
        if (page_tex) {
            SDL_DestroyTexture(page_tex);
            page_tex = nullptr;
        }

        if (!surf.empty()) {
            page_tex = SDL_CreateTexture(
                ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC,
                surf.width, surf.height);
            if (page_tex)
                SDL_UpdateTexture(page_tex, nullptr, surf.pixels.data(), surf.stride);
            surf_w = surf.width;
            surf_h = surf.height;
        } else {
            surf_w = surf_h = 0;
        }

        if (pending_scroll_bottom) {
            int vw = 1, vh = 1;
            viewport_size(vw, vh);
            scroll_y = std::max(0, surf_h + 2 * kMargin - vh);
            pending_scroll_bottom = false;
        }

        clamp_scroll();
        dirty_page = false;
        dirty_status = true;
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
        std::snprintf(right, sizeof right, "[%d/%zu]  %d%% (%s)  rot:%d",
                      page_idx + 1, pages.size(), pct, mode_tag, rot);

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
        if (dirty_status)
            rebuild_status();

        int rw = 1, rh = 1;
        SDL_GetRendererOutputSize(ren, &rw, &rh);
        const int vh = std::max(1, rh - kStatusHeight);

        // Matte background.
        SDL_SetRenderDrawColor(ren, 0x24, 0x24, 0x24, 0xff);
        SDL_RenderClear(ren);

        if (page_tex && surf_w > 0 && surf_h > 0) {
            const int x = (surf_w + 2 * kMargin <= rw)
                              ? (rw - surf_w) / 2
                              : (kMargin - scroll_x);
            const int y = (surf_h + 2 * kMargin <= vh)
                              ? (vh - surf_h) / 2
                              : (kMargin - scroll_y);

            SDL_Rect dst{ x, y, surf_w, surf_h };
            SDL_RenderCopy(ren, page_tex, nullptr, &dst);

            SDL_SetRenderDrawColor(ren, 0x10, 0x10, 0x10, 0xff);
            SDL_Rect border{ x - 1, y - 1, surf_w + 2, surf_h + 2 };
            SDL_RenderDrawRect(ren, &border);
        }

        if (status_tex) {
            SDL_Rect sdst{ 0, rh - kStatusHeight, rw, kStatusHeight };
            SDL_RenderCopy(ren, status_tex, nullptr, &sdst);
        }

        SDL_RenderPresent(ren);
    }

    void goto_page(int idx, bool at_bottom = false)
    {
        const int clamped = std::clamp(idx, 0, int(pages.size()) - 1);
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

        if (dy > 0 && scroll_y >= max_y && page_idx + 1 < int(pages.size())) {
            goto_page(page_idx + 1, false);
            return;
        }
        if (dy < 0 && scroll_y <= 0 && page_idx > 0) {
            goto_page(page_idx - 1, true);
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
        if (target_page != page_idx) {
            page_idx = target_page;
            scroll_x = 0;
            scroll_y = 0;
            pending_scroll_bottom = false;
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
                if (target >= 1 && target <= int(pages.size()))
                    goto_page(target - 1);
                else {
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

        case SDLK_ESCAPE:
            if (!hits.empty()) {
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
            goto_page(page_idx + 1);
            break;

        case SDLK_BACKSPACE:
        case SDLK_PAGEUP:
            goto_page(page_idx - 1);
            break;

        case SDLK_j:
            if (shift)
                goto_page(page_idx + 1);
            else
                pan_vertical(step);
            break;

        case SDLK_k:
            if (shift)
                goto_page(page_idx - 1);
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
        case SDLK_LEFT:
            scroll_x -= step;
            clamp_scroll();
            break;

        case SDLK_l:
        case SDLK_RIGHT:
            scroll_x += step;
            clamp_scroll();
            break;

        case SDLK_g:
            if (shift) {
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
                goto_page(0);
            } else {
                pending_g = true;
            }
            return;

        case SDLK_HOME:
            goto_page(0);
            break;

        case SDLK_END:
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
                        dirty_status = true;
                    }
                    break;

                case SDL_KEYDOWN:
                    if (mode == input_mode_t::normal)
                        handle_normal_key(ev.key.keysym);
                    else
                        handle_prompt_key(ev.key.keysym);
                    break;

                case SDL_TEXTINPUT:
                    if (mode != input_mode_t::normal) {
                        prompt_buf += ev.text.text;
                        dirty_status = true;
                    }
                    break;

                case SDL_MOUSEWHEEL: {
                    const bool ctrl = (SDL_GetModState() & KMOD_CTRL) != 0;
                    if (ctrl) {
                        if (ev.wheel.y > 0) zoom_by(1.15);
                        else if (ev.wheel.y < 0) zoom_by(1.0 / 1.15);
                    } else {
                        pan_vertical(-ev.wheel.y * 48);
                    }
                } break;

                default:
                    break;
                }
            } while (running && SDL_PollEvent(&ev));

            if (running)
                draw();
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
        if (std::strcmp(argv[i], "-v") == 0) {
            verbose = true;
        } else if (!path) {
            path = argv[i];
        } else {
            initial_page = std::atoi(argv[i]);
        }
    }

    if (!path || initial_page < 1) {
        std::fprintf(stderr, "usage: ypdf-view [-v] <file.pdf> [page]\n");
        return 2;
    }

    try {
        io::mapped_file_source src(path);

        auto doc = model::load(src.data(), src.data() + src.size());
        if (!doc) {
            std::fprintf(stderr, "ypdf-view: %s: unable to load PDF\n", path);
            return 1;
        }

        auto ps = model::pages(*doc);
        if (ps.empty()) {
            std::fprintf(stderr, "ypdf-view: %s: no pages found\n", path);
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
        std::fprintf(stderr, "ypdf-view: %s\n", e.what());
        return 2;
    }
}
