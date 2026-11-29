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
    if (!morphShouldRun()) {
        stopTransition();
        return;
    }

    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] onShape '%s'\n", shape.c_str());
    if (shape.empty() || shape == "clientside" || shape == "none") {
        currentShape.clear();
        stopTransition();
        return;
    }

    SMorphOutline next;
    if (!getOutline(shape, next)) {
        if (MORPH_DEBUG)
            std::fprintf(stderr, "[morph] no outline for '%s'\n", shape.c_str());
        // No vector data for this shape: stop morphing and let the theme draw it.
        currentShape = shape;
        stopTransition();
        return;
    }
    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] outline for '%s': %zu points\n", shape.c_str(), next.points.size());

    if (next.points.empty() || (currentShape == shape && to.valid))
        return;

    // The first shape request at boot has nothing to morph *from*. Just
    // initialize the state with it; never start a transition from an
    // uninitialized/null outline.
    if (!to.valid) {
        from         = next;
        to           = next;
        currentShape = shape;
        value        = 1.0;
        shown        = false;
        return;
    }

    SMorphOutline snapshot;
    if (shown && lastDrawn.valid)
        snapshot = lastDrawn;
    else if (transitioning)
        evaluate(std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count(), snapshot);
    else
        snapshot = to;

    if (snapshot.valid && snapshot.points.size() == next.points.size())
        SvgOutline::align(snapshot, next);
    else
        snapshot = next;

    int duration = 300;
    if (g_pConfigHandler && g_pConfigHandler->c_morphDuration)
        duration = std::clamp((int)g_pConfigHandler->c_morphDuration->value(), 50, 5000);

    double nextDamping = 0.7;
    if (g_pConfigHandler && g_pConfigHandler->c_morphDamping) {
        nextDamping = g_pConfigHandler->c_morphDamping->value();
        if (!std::isfinite(nextDamping))
            nextDamping = 0.7;
    }

    int stagger = 30;
    if (g_pConfigHandler && g_pConfigHandler->c_morphStagger)
        stagger = std::clamp((int)g_pConfigHandler->c_morphStagger->value(), 0, 1000);

    from             = snapshot;
    to               = next;
    currentShape     = shape;
    durationSeconds  = duration / 1000.0;
    damping          = std::clamp(nextDamping, 0.1, 1.0);
    staggerSeconds   = stagger / 1000.0;
    spring           = MorphSpring::SSpring{durationSeconds, damping};
    vertexDelays     = SvgOutline::staggerPhases(to);
    vertexProgress.resize(to.points.size());
    for (auto& delay : vertexDelays)
        delay *= staggerSeconds;

    value        = 0.0;
    transitioning = true;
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
    if (!current.valid || current.points.empty()) {
        shown = false;
        return;
    }

    if (MORPH_DEBUG)
        std::fprintf(stderr, "[morph] rasterize t=%.3f px=%d\n", value, rasterPx);

    shown = false;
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

    const auto& style = current.style;
    const bool  hasFill = style.fill.a > 0.0001;
    const bool  hasStroke = style.stroke.a > 0.0001 && style.strokeWidth > 0.0;

    auto paint = [&]() {
        if (hasFill) {
            cairo_set_source_rgba(cr, style.fill.r, style.fill.g, style.fill.b, style.fill.a);
            if (hasStroke)
                cairo_fill_preserve(cr);
            else
                cairo_fill(cr);
        }

        if (hasStroke) {
            cairo_set_source_rgba(cr, style.stroke.r, style.stroke.g, style.stroke.b, style.stroke.a);
            cairo_set_line_width(cr, style.strokeWidth * scale);
            cairo_stroke(cr);
        }
    };

    if (style.opacity < 0.9999) {
        cairo_push_group(cr);
        paint();
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, std::clamp(style.opacity, 0.0, 1.0));
    } else
        paint();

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

    const auto& as = a.style;
    const auto& bs = b.style;
    m = std::max({m, std::abs(as.fill.r - bs.fill.r), std::abs(as.fill.g - bs.fill.g), std::abs(as.fill.b - bs.fill.b), std::abs(as.fill.a - bs.fill.a),
                  std::abs(as.stroke.r - bs.stroke.r), std::abs(as.stroke.g - bs.stroke.g), std::abs(as.stroke.b - bs.stroke.b), std::abs(as.stroke.a - bs.stroke.a),
                  std::abs(as.strokeWidth - bs.strokeWidth) * px, std::abs(as.opacity - bs.opacity)});

    return m * px;
}

void CMorphHandler::evaluate(double elapsed, SMorphOutline& out) {
    value = spring.value(elapsed);

    if (staggerSeconds <= 0.0 || vertexDelays.size() != to.points.size()) {
        SvgOutline::interpolateInto(from, to, value, out);
        return;
    }

    for (size_t i = 0; i < vertexDelays.size(); ++i)
        vertexProgress[i] = spring.value(std::max(0.0, elapsed - vertexDelays[i]));

    SvgOutline::interpolateInto(from, to, vertexProgress, value, out);
}

bool CMorphHandler::stopTransition(bool keepShape) {
    const bool changed = transitioning || shown;
    transitioning = false;
    value         = 1.0;
    shown         = false;
    if (!keepShape) {
        from.clear();
        to.clear();
    }
    lastDrawn.clear();
    lastRasterPx = 0;
    vertexDelays.clear();
    vertexProgress.clear();
    return changed;
}

void CMorphHandler::onTick(Pointer::CPointerManager* pointers, double zoom) {
    if (!morphShouldRun()) {
        if (stopTransition() && pointers) {
            pointers->updateCursorBackend();
            pointers->damageIfSoftware();
        }
        return;
    }

    if (!transitioning || !to.valid)
        return;

    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count();

    if (elapsed >= durationSeconds + staggerSeconds) {
        // Hand the cursor back to the theme once every vertex has settled.
        stopTransition(true);
        if (pointers) {
            pointers->updateCursorBackend();
            pointers->damageIfSoftware();
        }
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

    evaluate(elapsed, scratch);

    // Skip frames that would be visually identical to what is already shown.
    if (shown && rasterPx == lastRasterPx && maxDisplacement(scratch, lastDrawn, rasterPx) < 0.25)
        return;

    rasterize(scratch);
    lastDrawn    = scratch;
    lastRasterPx = rasterPx;

    if (pointers) {
        pointers->updateCursorBackend();
        pointers->damageIfSoftware();
    }
}

bool CMorphHandler::active() const {
    return shown && texture != nullptr;
}

bool CMorphHandler::pending() const {
    return transitioning;
}

SP<Render::ITexture> CMorphHandler::getTexture() const {
    return texture;
}

Vector2D CMorphHandler::getHotspot() const {
    return hotspot;
}
