#include "Morph.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cairo/cairo.h>

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include "../globals.hpp"
#include "../config/ConfigManager.hpp"
#include "SvgOutline.hpp"

using namespace Hyprutils::Math;

CMorphHandler::CMorphHandler() = default;

CMorphHandler::~CMorphHandler() = default;

bool CMorphHandler::ensureManager() {
    if (manager)
        return true;

    if (!Pointer::Cursor::mgr())
        return false;

    std::string name = Pointer::Cursor::mgr()->m_theme;
    if (name.empty()) {
        if (const char* envTheme = std::getenv("HYPRCURSOR_THEME"))
            name = envTheme;
    }
    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] ensureManager theme='%s'\n", name.c_str());
    if (name.empty())
        return false;

    auto options                 = Hyprcursor::SManagerOptions();
    options.allowDefaultFallback = true;
    manager                      = makeUnique<Hyprcursor::CHyprcursorManager>(name.c_str(), options);

    if (!manager->valid()) {
        if (std::getenv("DC_MORPH"))
            std::fprintf(stderr, "[morph] manager invalid for '%s'\n", name.c_str());
        manager.reset();
        return false;
    }
    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] manager ready for '%s'\n", name.c_str());

    themeName = name;
    return true;
}

bool CMorphHandler::getOutline(const std::string& shape, SMorphOutline& out) {
    auto it = cache.find(shape);
    if (it != cache.end()) {
        out = it->second;
        return out.valid;
    }

    if (!ensureManager())
        return false;

    // The compositor uses cursor-shape protocol names while hyprcursor themes
    // use their own names (e.g. left_ptr -> default).
    static const std::unordered_map<std::string, std::string> ALIASES{
        {"left_ptr", "default"}, {"arrow", "default"}, {"xterm", "text"}, {"ibeam", "text"}, {"hand", "pointer"}, {"hand2", "pointer"},
    };
    std::string themeShape = shape;
    if (auto alias = ALIASES.find(shape); alias != ALIASES.end())
        themeShape = alias->second;

    auto data = manager->getRawShapeData(themeShape.c_str());
    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] raw '%s' type=%d images=%zu\n", themeShape.c_str(), (int)data.type, data.images.size());
    if (data.images.empty() && themeShape != shape) {
        data = manager->getRawShapeData(shape.c_str());
        if (std::getenv("DC_MORPH"))
            std::fprintf(stderr, "[morph] raw fallback '%s' type=%d images=%zu\n", shape.c_str(), (int)data.type, data.images.size());
    }
    SMorphOutline parsed;

    if (data.type == HC_DATA_SVG && !data.images.empty()) {
        const auto& raw = data.images.front().data;
        parsed          = SvgOutline::extract(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()), SAMPLES);
        parsed.hotspot  = {data.hotspotX, data.hotspotY};
    }

    cache[shape] = parsed;
    out          = parsed;
    return parsed.valid;
}

static bool morphShouldRun() {
    return g_pConfigHandler && g_pConfigHandler->c_morphEnabled && g_pConfigHandler->c_morphEnabled->value();
}

void CMorphHandler::onShape(const std::string& shape) {
    if (!morphShouldRun())
        return;

    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] onShape '%s'\n", shape.c_str());
    if (shape.empty() || shape == "clientside" || shape == "none") {
        from.clear();
        to.clear();
        currentShape.clear();
        value = 1.0;
        velocity = 0.0;
        buffer.reset();
        texture.reset();
        return;
    }

    SMorphOutline next;
    if (!getOutline(shape, next)) {
        if (std::getenv("DC_MORPH"))
            std::fprintf(stderr, "[morph] no outline for '%s'\n", shape.c_str());
        // No vector data for this shape: stop morphing and let the theme draw it.
        if (texture) {
            buffer.reset();
            texture.reset();
        }
        currentShape = shape;
        return;
    }
    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] outline for '%s': %zu points\n", shape.c_str(), next.points.size());

    if (next.points.empty() || (currentShape == shape && to.valid))
        return;

    // The first shape request at boot has nothing to morph *from*. Just
    // initialize the state with it; never start a transition from an
    // uninitialized/null outline or lock software cursors for it.
    if (!to.valid) {
        from         = next;
        to           = next;
        currentShape = shape;
        value        = 1.0;
        velocity     = 0.0;
        buffer.reset();
        texture.reset();
        return;
    }

    SMorphOutline snapshot;
    if (to.valid && to.points.size() == next.points.size()) {
        if (value < 1.0 && from.valid && from.points.size() == to.points.size())
            snapshot = SvgOutline::interpolate(from, to, std::clamp(value, 0.0, 1.0));
        else
            // The previous morph already finished: start from the shape that
            // is actually on screen, not from the new target.
            snapshot = to;
        snapshot.hotspot = to.hotspot;
    } else {
        snapshot = next;
    }

    from         = snapshot;
    to           = next;
    currentShape = shape;
    value        = 0.0;
    velocity     = 0.0;
}

void CMorphHandler::rasterize(const SMorphOutline& current) {
    if (!current.valid || current.points.empty())
        return;

    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] rasterize t=%.3f\n", value);

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, rasterPx, rasterPx);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return;
    }

    cairo_t* cr = cairo_create(surf);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_BEST);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    const double scale = (double)rasterPx;
    cairo_move_to(cr, current.points[0].x * scale, current.points[0].y * scale);
    for (size_t i = 1; i < current.points.size(); ++i)
        cairo_line_to(cr, current.points[i].x * scale, current.points[i].y * scale);
    cairo_close_path(cr);

    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 1.0);
    cairo_fill_preserve(cr);

    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);
    cairo_set_line_width(cr, std::max(1.0, scale / 24.0));
    cairo_stroke(cr);

    cairo_destroy(cr);

    buffer  = makeShared<Pointer::Cursor::CCursorBuffer>(surf, Vector2D{rasterPx, rasterPx},
                                                         Vector2D{current.hotspot.x * rasterPx, current.hotspot.y * rasterPx});
    texture = g_pHyprRenderer->createTexture(SP<Aquamarine::IBuffer>(buffer));
    cairo_surface_destroy(surf);
    if (std::getenv("DC_MORPH"))
        std::fprintf(stderr, "[morph] texture=%p\n", (void*)texture.get());
}

void CMorphHandler::onTick(Pointer::CPointerManager* pointers) {
    if (!morphShouldRun() || !to.valid || value >= 1.0)
        return;

    int duration = 300;
    if (g_pConfigHandler && g_pConfigHandler->c_morphDuration)
        duration = std::clamp((int)g_pConfigHandler->c_morphDuration->value(), 50, 5000);

    // Critically damped spring: ~99% settled after omega * t = 6.6.
    const double omega    = 6.6 / (duration / 1000.0);
    const double k        = omega * omega;
    const double damping  = 2.0 * omega;
    const double dt       = 1.0 / 60.0;

    if (pointers) {
        const double base = pointers->m_currentCursorImage.size.x * pointers->m_currentCursorImage.scale;
        rasterPx          = std::clamp((int)std::round(base * 2.0), 48, 256);
    }

    velocity += ((1.0 - value) * k - velocity * damping) * dt;
    value += velocity * dt;

    if (value >= 0.99) {
        value = 1.0;
        // Hand the cursor back to the theme once the morph has settled.
        buffer.reset();
        texture.reset();
        if (pointers)
            pointers->damageIfSoftware();
        return;
    }

    rasterize(SvgOutline::interpolate(from, to, std::clamp(value, 0.0, 1.0)));
    if (pointers)
        pointers->damageIfSoftware();
}

bool CMorphHandler::active() const {
    return texture != nullptr;
}

bool CMorphHandler::pending() const {
    return to.valid && value < 1.0;
}

SP<Render::ITexture> CMorphHandler::getTexture() const {
    return texture;
}

SP<Pointer::Cursor::CCursorBuffer> CMorphHandler::getBuffer() const {
    return buffer;
}
