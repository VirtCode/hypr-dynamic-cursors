#include "Morph.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cairo/cairo.h>
#include <drm_fourcc.h>

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprutils/math/Region.hpp>

#include "../globals.hpp"
#include "../config/ConfigManager.hpp"
#include "SvgOutline.hpp"

using namespace Hyprutils::Math;

// looked up once; getenv scans the whole environment on every call
static const bool MORPH_DEBUG = std::getenv("DC_MORPH") != nullptr;

CMorphHandler::CMorphHandler() = default;

CMorphHandler::~CMorphHandler() {
    if (cr)
        cairo_destroy(cr);
    if (surf)
        cairo_surface_destroy(surf);
}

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
    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] ensureManager theme='%s'\n", name.c_str());
    if (name.empty())
        return false;

    auto options                 = Hyprcursor::SManagerOptions();
    options.allowDefaultFallback = true;
    manager                      = makeUnique<Hyprcursor::CHyprcursorManager>(name.c_str(), options);

    if (!manager->valid()) {
        if (MORPH_DEBUG)
            std::fprintf(stderr, "[morph] manager invalid for '%s'\n", name.c_str());
        manager.reset();
        return false;
    }
    if (MORPH_DEBUG)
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
    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] raw '%s' type=%d images=%zu\n", themeShape.c_str(), (int)data.type, data.images.size());
    if (data.images.empty() && themeShape != shape) {
        data = manager->getRawShapeData(shape.c_str());
        if (MORPH_DEBUG)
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

    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] onShape '%s'\n", shape.c_str());
    if (shape.empty() || shape == "clientside" || shape == "none") {
        from.clear();
        to.clear();
        currentShape.clear();
        value = 1.0;
        shown = false;
        return;
    }

    SMorphOutline next;
    if (!getOutline(shape, next)) {
        if (MORPH_DEBUG)
            std::fprintf(stderr, "[morph] no outline for '%s'\n", shape.c_str());
        // No vector data for this shape: stop morphing and let the theme draw it.
        shown        = false;
        currentShape = shape;
        return;
    }
    if (MORPH_DEBUG)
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
        shown        = false;
        return;
    }

    SMorphOutline snapshot;
    if (to.valid && to.points.size() == next.points.size()) {
        if (value < 1.0 && from.valid && from.points.size() == to.points.size())
            SvgOutline::interpolateInto(from, to, std::clamp(value, 0.0, 1.0), snapshot);
        else
            // The previous morph already finished: start from the shape that
            // is actually on screen, not from the new target.
            snapshot = to;
        // (the snapshot's hotspot is already the interpolated one; overwriting it
        // with `to.hotspot` made the hotspot jump when retargeting mid-morph)
        // pair up vertices so the shapes do not twist through each other
        SvgOutline::align(snapshot, next);
    } else {
        snapshot = next;
    }

    from         = snapshot;
    to           = next;
    currentShape = shape;
    value        = 0.0;
    startedAt    = std::chrono::steady_clock::now();
    lastDrawn.clear();
    lastRasterPx = 0;
}

bool CMorphHandler::ensureTarget() {
    if (surf && cr && surfPx == rasterPx)
        return true;

    // size changed (or first use): rebuild the target. The texture is rebuilt
    // lazily by rasterize() since its size has to match.
    if (cr)
        cairo_destroy(cr);
    if (surf)
        cairo_surface_destroy(surf);
    cr   = nullptr;
    surf = nullptr;
    texture.reset();

    surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, rasterPx, rasterPx);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        surf = nullptr;
        return false;
    }

    cr = cairo_create(surf);
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS) {
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        cr   = nullptr;
        surf = nullptr;
        return false;
    }

    cairo_set_antialias(cr, CAIRO_ANTIALIAS_BEST);
    surfPx = rasterPx;
    return true;
}

void CMorphHandler::rasterize(const SMorphOutline& current) {
    if (!current.valid || current.points.empty())
        return;

    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] rasterize t=%.3f px=%d\n", value, rasterPx);

    if (!ensureTarget())
        return;

    cairo_new_path(cr);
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

    // cairo may defer drawing; make sure the pixels are really in memory
    cairo_surface_flush(surf);

    uint8_t*       pixels = cairo_image_surface_get_data(surf);
    const uint32_t stride = cairo_image_surface_get_stride(surf);
    const Vector2D size{(double)rasterPx, (double)rasterPx};

    // Same pattern Hyprland uses for shm surfaces (SSurfaceState::updateSynchronousTexture):
    // upload into the existing texture when it is still the right size, otherwise create it.
    if (texture && texture->m_isSynchronous && texture->m_size == size)
        texture->update(DRM_FORMAT_ARGB8888, pixels, stride, CRegion(0, 0, size.x, size.y));
    else
        texture = g_pHyprRenderer->createTexture(DRM_FORMAT_ARGB8888, pixels, stride, size);

    hotspot = current.hotspot;
    shown   = texture && texture->ok();

    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] texture=%p shown=%d\n", (void*)texture.get(), (int)shown);
}

// largest distance (in raster pixels) any vertex or the hotspot moved between two outlines
static double maxDisplacement(const SMorphOutline& a, const SMorphOutline& b, double px) {
    if (!a.valid || !b.valid || a.points.size() != b.points.size())
        return 1e9;

    double m = std::hypot(a.hotspot.x - b.hotspot.x, a.hotspot.y - b.hotspot.y);
    for (size_t i = 0; i < a.points.size(); ++i)
        m = std::max(m, std::hypot(a.points[i].x - b.points[i].x, a.points[i].y - b.points[i].y));

    return m * px;
}

void CMorphHandler::onTick(Pointer::CPointerManager* pointers, double zoom) {
    if (!morphShouldRun() || !to.valid || value >= 1.0)
        return;

    int duration = 300;
    if (g_pConfigHandler && g_pConfigHandler->c_morphDuration)
        duration = std::clamp((int)g_pConfigHandler->c_morphDuration->value(), 50, 5000);

    const double seconds = duration / 1000.0;
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count();

    // Critically damped spring in closed form: x(t) = 1 - (1 + w t) e^(-w t).
    // This is exact and independent of tick rate, unlike integrating with a
    // fixed dt. w is chosen so the morph is 99.7% settled after `duration`.
    constexpr double SETTLE = 8.0;
    if (elapsed >= seconds)
        value = 1.0;
    else {
        const double x = SETTLE / seconds * elapsed;
        value          = 1.0 - (1.0 + x) * std::exp(-x);
    }

    if (value >= 1.0) {
        // Hand the cursor back to the theme once the morph has settled. The
        // texture is kept so the next morph does not have to create it again.
        shown = false;
        lastDrawn.clear();
        if (pointers)
            pointers->damageIfSoftware();
        return;
    }

    // Raster at roughly the size it is shown at, rounded to 16px steps so the
    // size does not change every tick while the shake zoom is ramping.
    // SCursorImageData::size is already in device pixels (see PointerManager.hpp),
    // so it must not be multiplied by the image scale again.
    if (pointers) {
        const double base = pointers->m_currentCursorImage.size.x;
        rasterPx          = std::clamp((int)(std::ceil(base * 1.25 * std::max(1.0, zoom) / 16.0) * 16), 32, 256);
    }

    SvgOutline::interpolateInto(from, to, value, scratch);

    // Skip frames that would be visually identical to what is already shown.
    if (shown && rasterPx == lastRasterPx && maxDisplacement(scratch, lastDrawn, rasterPx) < 0.25)
        return;

    rasterize(scratch);
    lastDrawn    = scratch;
    lastRasterPx = rasterPx;

    if (pointers)
        pointers->damageIfSoftware();
}

bool CMorphHandler::active() const {
    return shown && texture != nullptr;
}

bool CMorphHandler::pending() const {
    return to.valid && value < 1.0;
}

SP<Render::ITexture> CMorphHandler::getTexture() const {
    return texture;
}

Vector2D CMorphHandler::getHotspot() const {
    return hotspot;
}
