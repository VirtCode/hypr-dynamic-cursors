#pragma once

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
    void onTick(Pointer::CPointerManager* pointers);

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

    double value = 1.0, velocity = 0.0;

    SP<Pointer::Cursor::CCursorBuffer> buffer;
    SP<Render::ITexture>               texture;

    // Rasterized at the cursor's display size (with headroom for shake zoom)
    // so antialiased edges stay crisp instead of being upscaled.
    int rasterPx = 192;

    static constexpr int SAMPLES = 96;
};
