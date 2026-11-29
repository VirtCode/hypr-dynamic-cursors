#pragma once

#include <chrono>
#include <hyprcursor/hyprcursor.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/memory/UniquePtr.hpp>
#include <string>
#include <unordered_map>

#define private public
#include <hyprland/src/pointer/PointerManager.hpp>
#include <hyprland/src/pointer/cursor/CursorManager.hpp>
#undef private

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

    bool                                    active() const;
    bool                                    pending() const;
    SP<Render::ITexture>                    getTexture() const;
    SP<Pointer::Cursor::CCursorBuffer>      getBuffer() const;

  private:
    bool ensureManager();
    bool getOutline(const std::string& shape, SMorphOutline& out);
    void rasterize(const SMorphOutline& current);

    UP<Hyprcursor::CHyprcursorManager>              manager;
    std::string                                     themeName;
    std::unordered_map<std::string, SMorphOutline>  cache;

    SMorphOutline from;
    SMorphOutline to;
    std::string   currentShape;

    // morph progress in 0..1, derived from wall-clock time so it is independent
    // of how often (or how evenly) we are ticked
    double                                value = 1.0;
    std::chrono::steady_clock::time_point startedAt;

    // reused every frame to avoid per-tick allocations
    SMorphOutline scratch;
    // what the current texture shows, to skip frames that would look identical
    SMorphOutline lastDrawn;
    int           lastRasterPx = 0;

    SP<Pointer::Cursor::CCursorBuffer> buffer;
    SP<Render::ITexture>               texture;

    // Rasterized at the cursor's display size (with headroom for shake zoom)
    // so antialiased edges stay crisp instead of being upscaled.
    int rasterPx = 192;

    static constexpr int SAMPLES = 96;
};
