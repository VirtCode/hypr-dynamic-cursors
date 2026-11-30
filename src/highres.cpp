#include <any>    // IWYU pragma: keep
#include <chrono> // IWYU pragma: keep
#define private public
#include <hyprland/src/pointer/cursor/CursorManager.hpp>
#undef private

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprcursor/hyprcursor.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include <chrono>
#include <cmath>
#include <future>
#include <numbers>

#include "highres.hpp"
#include "config/ConfigManager.hpp"

CHighresHandler::CHighresHandler() {
    // load stuff on creation
    update();

    // and reload on config reload
    // config.reloaded fires while values are still being refreshed; reading a
    // plugin CIntValue there can hit an unbound CConfigValue and assert.
    // props_refreshed fires after the refresh pass, so values are safe to read.
    static const auto LISTENER = Event::bus()->m_events.config.props_refreshed.listen([&](const bool) -> void { update(); });
}

static void hcLogger(enum eHyprcursorLogLevel level, char* message) {
    if (level == HC_LOG_TRACE)
        return;
    LOG(Log::INFO, "[hc (dynamic)] {}", message);
}

void CHighresHandler::update() {
    static auto PUSEHYPRCURSOR = CConfigValue<Config::INTEGER>("cursor:enable_hyprcursor");
    // This also runs from config events, where plugin values may still be
    // unbound. Resolve the press options by name and check good() first.
    static auto PRESSENABLED = CConfigValue<Config::BOOL>("plugin:dynamic-cursors:press:enabled");
    static auto PRESSANGLE   = CConfigValue<Config::INTEGER>("plugin:dynamic-cursors:press:angle");
    static auto PRESSDISTANCE = CConfigValue<Config::FLOAT>("plugin:dynamic-cursors:press:distance");

    const bool pressOn = PRESSENABLED.good() && *PRESSENABLED;

    if (!g_pConfigHandler->isEnabled() || !CONFIG(highresEnabled) || !*PUSEHYPRCURSOR || (!CONFIG(shakeEnabled) && !pressOn)) {
        // free manager if no longer enabled
        if (manager) {
            manager = nullptr;
            texture = nullptr;
            buffer  = nullptr;
        }

        return;
    }

    std::string name = Pointer::Cursor::mgr()->m_theme;

    // Do not read the plugin's CIntValue here: this runs from a config event,
    // where that value can still be unbound and value() asserts. A plain
    // CConfigValue resolves by name and reports good() instead.
    static auto PSIZE = CConfigValue<Config::INTEGER>("plugin:dynamic-cursors:hyprcursor:resolution");
    int         cfgSize = PSIZE.good() ? (int)*PSIZE : -1;

    double pressNear = 1.0;
    if (pressOn && PRESSANGLE.good() && PRESSDISTANCE.good())
        pressNear = 1.0 + std::sin((float)*PRESSANGLE * std::numbers::pi / 180.0) / std::max(1.f, (float)*PRESSDISTANCE);

    unsigned int size = cfgSize != -1 ? cfgSize :
                        std::round(Pointer::Cursor::mgr()->m_currentStyleInfo.size *
                                   std::max(CONFIG(shakeBase) * 1.5f, (float)(pressNear * 1.5))); // headroom for growth / magnification

    // we already have loaded the same theme and size
    if (manager && loadedName == name && loadedSize == size)
        return;

    // we are currently loading another theme
    if (managerFuture) {
        // in this case we don't do anything as proceeding would block until the future is done (thanks cpp apis)
        // we just skip the update, but when retrieving the future we check again and then these changes will be loaded

        LOG(Log::INFO, "Skipping hyprcursor theme reload for dynamic cursors because one is already being loaded");
        return;
    }

    style = Hyprcursor::SCursorStyleInfo{size};

    loadedSize = size;
    loadedName = name;

    LOG(Log::INFO, "Creating future for loading hyprcursor theme for dynamic cursors");

    auto fut = std::async(std::launch::async, [=, style = style]() -> UP<Hyprcursor::CHyprcursorManager> {
        LOG(Log::INFO, "Starting to load hyprcursor theme '{}' of size {} for dynamic cursors asynchronously ...", name, size);
        auto time = std::chrono::system_clock::now();

        auto options                 = Hyprcursor::SManagerOptions();
        options.logFn                = hcLogger;
        options.allowDefaultFallback = true;

        auto manager = makeUnique<Hyprcursor::CHyprcursorManager>(name.empty() ? nullptr : name.c_str(), options);

        if (!manager->valid()) {
            LOG(Log::ERR, "... hyprcursor for dynamic cursors failed loading theme '{}', falling back to pixelated trash.", name);
            return nullptr;
        }

        manager->loadThemeStyle(style);

        float ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now() - time).count();
        LOG(Log::INFO, "... hyprcursor for dynamic cursors loading finished, took {}ms", ms);

        return manager;
    });

    manager       = nullptr; // free old manager
    managerFuture = makeUnique<std::future<UP<Hyprcursor::CHyprcursorManager>>>(std::move(fut));
}

void CHighresHandler::loadShape(const std::string& name) {
    if (!manager) {
        // don't show old, potentially outdated shapes
        texture = nullptr;
        buffer  = nullptr;

        if (!managerFuture || managerFuture->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;

        LOG(Log::INFO, "Future for hyprcursor theme for dynamic cursors is ready, using new theme");
        manager       = managerFuture->get();
        managerFuture = nullptr;

        if (!manager)
            return; // could've failed
        else {
            // in case someone has updated the theme again in the meantime
            update();
            if (!manager)
                return; // new manager could be on the way
        }
    }

    Hyprcursor::SCursorShapeData shape = manager->getShape(name.c_str(), style);

    // try load fallback image
    if (shape.images.size() == 0) {
        shape = manager->getShape(CONFIG(highresFallback).c_str(), style);

        if (shape.images.size() == 0) {
            LOG(Log::WARN, "Failed to load fallback shape {}, for shape {}!", CONFIG(highresFallback), name);

            texture = nullptr;
            buffer  = nullptr;
            return;
        }
    }

    buffer = makeShared<Pointer::Cursor::CCursorBuffer>(shape.images[0].surface, Vector2D{shape.images[0].size, shape.images[0].size},
                                                        Vector2D{shape.images[0].hotspotX, shape.images[0].hotspotY});

    texture = g_pHyprRenderer->createTexture(SP<Aquamarine::IBuffer>(buffer));
}

SP<Render::ITexture> CHighresHandler::getTexture() {
    return texture;
}

SP<Pointer::Cursor::CCursorBuffer> CHighresHandler::getBuffer() {
    return buffer;
}
