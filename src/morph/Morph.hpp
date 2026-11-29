#pragma once

#include <cairo/cairo.h>
#include <chrono>
#include <hyprcursor/hyprcursor.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/memory/UniquePtr.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#define private public
#include <hyprland/src/pointer/PointerManager.hpp>
#include <hyprland/src/pointer/cursor/CursorManager.hpp>
#undef private

#include "Spring.hpp"
#include "SvgOutline.hpp"

class CMorphHandler {
  public:
    CMorphHandler();
    ~CMorphHandler();

    // Called whenever the compositor requests a new server-side cursor shape.
    void onShape(const std::string& shape);

    // Advance the spring and rasterize a new frame when needed.
    // `zoom` is the current shake magnification, used to size the raster.
    void onTick(Pointer::CPointerManager* pointers, double zoom = 1.0);

    // whether a morph frame is currently what should be drawn instead of the theme's shape
    bool                 active() const;
    bool                 pending() const;
    SP<Render::ITexture> getTexture() const;
    // hotspot of the current morph frame, normalized to 0..1 of the texture
    Vector2D getHotspot() const;

  private:
    bool ensureManager();
    bool getOutline(const std::string& shape, SMorphOutline& out);
    bool ensureTarget();
    void rasterize(const SMorphOutline& current);
    void evaluate(double elapsed, SMorphOutline& out);
    bool stopTransition(bool keepShape = false);

    UP<Hyprcursor::CHyprcursorManager>              manager;
    std::string                                     themeName;
    std::unordered_map<std::string, SMorphOutline>  cache;

    SMorphOutline from;
    SMorphOutline to;
    std::string   currentShape;

    // Global, un-staggered spring progress. It may exceed 1 while underdamped.
    double                                value = 1.0;
    bool                                  transitioning = false;
    std::chrono::steady_clock::time_point startedAt;
    MorphSpring::SSpring                   spring;

    // Transition parameters are frozen when a new shape is requested.
    double durationSeconds = 0.3;
    double damping         = 0.7;
    double staggerSeconds  = 0.03;

    // reused every frame to avoid per-tick allocations
    SMorphOutline        scratch;
    std::vector<double> vertexDelays;
    std::vector<double> vertexProgress;
    // what the current texture shows, to skip frames that would look identical
    SMorphOutline lastDrawn;
    int           lastRasterPx = 0;

    // Persistent render target. The cairo surface/context and the GPU texture
    // are created once per raster size and then reused, so a frame only costs
    // a cairo redraw and a glTexSubImage2D instead of allocating a surface, a
    // CPU-side pixel copy and a brand new GL texture every tick.
    cairo_surface_t*     surf   = nullptr;
    cairo_t*             cr     = nullptr;
    int                  surfPx = 0;
    SP<Render::ITexture> texture;
    bool                 shown = false; // texture holds a frame that should be drawn
    Vector2D             hotspot{0.5, 0.5};

    // Rasterized at the cursor's display size (with headroom for shake zoom)
    // so antialiased edges stay crisp instead of being upscaled.
    int rasterPx = 192;

    static constexpr int SAMPLES = 96;
};
