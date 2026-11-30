#include <any>    // IWYU pragma: keep
#include <chrono> // IWYU pragma: keep
#define private public
#include <hyprland/src/errorOverlay/Overlay.hpp>
#undef private

#include <hyprland/src/config/lua/bindings/LuaBindingsInternal.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/errorOverlay/Overlay.hpp>
#include <hyprutils/memory/UniquePtr.hpp>

#include "../globals.hpp"
#include "../cursor.hpp"
#include "ShapeRule.hpp"
#include "ConfigManager.hpp"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
}

CConfigHandler::CConfigHandler() {
    m_shapeRules = makeUnique<CShapeRuleHandler>();

    // add config variables
    // clang-format off
    c_enabled         = conf(NS("enabled"),                true,                   "global toggle for the plugin");
    c_mode            = prop(NS("mode"),                   "tilt",                 "sets the cursor behaviour (tilt, rotate, stretch, none)", {{"tilt", MODE_TILT}, {"rotate", MODE_ROTATE}, {"stretch", MODE_STRETCH}, {"none", MODE_NONE}});
    c_threshold       = conf(NS("threshold"),              2,                      "minimum angle difference in degrees after which the shape is changed");

    c_shakeEnabled    = conf(NS("shake:enabled"),          true,                   "enables shake to find");
    c_shakeEffects    = conf(NS("shake:effects"),          false,                  "show cursor behaviour while shaking");
    c_shakeIPC        = conf(NS("shake:ipc"),              false,                  "enable ipc events for shake");
    c_shakeThreshold  = conf(NS("shake:threshold"),        6.0f,                   "controls how soon a shake is detected");
    c_shakeBase       = conf(NS("shake:base"),             4.0f,                   "magnification level immediately after shake start");
    c_shakeSpeed      = conf(NS("shake:speed"),            4.0f,                   "magnification increase per second when continuing to shake");
    c_shakeInfluence  = conf(NS("shake:influence"),        0.0f,                   "how much the speed is influenced by the current shake intensity");
    c_shakeLimit      = conf(NS("shake:limit"),            0.0f,                   "maximal magnification the cursor can reach");
    c_shakeTimeout    = conf(NS("shake:timeout"),          2000,                   "time in milliseconds the cursor will stay magnified after a shake has ended");

    c_highresEnabled  = conf(NS("hyprcursor:enabled"),     true,                   "enable dedicated hyprcursor support");
    c_morphEnabled    = conf(NS("morph:enabled"),          false,                  "morph between server-side cursor shapes using SVG outlines");
    c_morphDuration   = conf(NS("morph:duration"),         300,                    "morph duration in milliseconds");
    c_morphDamping    = conf(NS("morph:damping"),          0.7f,                   "morph damping factor; 1.0 is critical damping, lower values are bouncy");
    c_morphStagger    = conf(NS("morph:stagger"),          30,                     "maximum per-vertex morph delay in milliseconds");
    c_highresNearest  = conf(NS("hyprcursor:nearest"),     1,                      "use nearest-neighbour scaling when magnifying beyond texture size");
    c_highresFallback = conf(NS("hyprcursor:fallback"),    "clientside",           "shape to use when clientside cursors are being magnified");
    c_highresSize     = conf(NS("hyprcursor:resolution"),  -1,                     "resolution in pixels to load the magnified shapes at");

    c_pressEnabled    = conf(NS("press:enabled"),           true,                   "dip the cursor into the page while a button is held");
    c_pressAngle      = conf(NS("press:angle"),             55,                     "maximum pitch of the cursor while pressed, in degrees");
    c_pressDistance   = conf(NS("press:distance"),          4.0f,                   "virtual camera distance in cursor heights; lower means stronger perspective");
    c_pressDuration   = conf(NS("press:duration"),          220,                    "time in milliseconds for the press spring to settle");
    c_pressDamping    = conf(NS("press:damping"),           0.85f,                  "press spring damping; 1.0 is critical, lower values are bouncy");
    c_pressButton     = conf(NS("press:button"),            0x110,                  "button which triggers the dip (0x110 = left click)");

    c_tiltFunction    = prop(NS("tilt:activation"),        "negative_quadratic",   "relationship between speed and tilt (linear, quadratic, negative_quadratic)", {{"linear", ACTIVATION_LINEAR}, {"quadratic", ACTIVATION_QUADRATIC}, {"negative_quadratic", ACTIVATION_NEGATIVE_QUADRATIC}});
    c_tiltLimit       = prop(NS("tilt:limit"),             5000,                   "controls at which speed the full tilt is reached");
    c_tiltWindow      = prop(NS("tilt:window"),            100,                    "time window over which the speed is calculated");
    c_tiltFull        = prop(NS("tilt:full"),              60,                     "full tilt for each side in degrees");

    c_stretchFunction = prop(NS("stretch:activation"),     "negative_quadratic",   "relationship between speed and stretch amount (linear, quadratic, negative_quadratic)", {{"linear", ACTIVATION_LINEAR}, {"quadratic", ACTIVATION_QUADRATIC}, {"negative_quadratic", ACTIVATION_NEGATIVE_QUADRATIC}});
    c_stretchLimit    = prop(NS("stretch:limit"),          3000,                   "controls at which speed the full stretch is reached");
    c_stretchWindow   = prop(NS("stretch:window"),         100,                    "time window over which the speed is calculated");

    c_rotateLength    = prop(NS("rotate:length"),          20,                     "length in px of the simulated stick used to rotate the cursor");
    c_rotateOffset    = prop(NS("rotate:offset"),          0.0f,                   "clockwise offset applied to the angle in degrees");

    c_hwDebug         = conf(NS("hw_debug"),               false,                  "enable hardware debug mode");
    c_ignoreWarps     = conf(NS("ignore_warps"),           true,                   "ignore cursor warps");
    // clang-format on

    // add shape rule handlers
    HyprlandAPI::addLuaFunction(PHANDLE, "dynamic_cursors", "shape_rule", ::luaShapeRule);

    // clear shape rules on reload
    static const auto LISTENER_PRE  = Event::bus()->m_events.config.preReload.listen([&]() -> void { m_shapeRules->clear(); });
    static const auto LISTENER_POST = Event::bus()->m_events.config.reloaded.listen([&]() -> void {
        std::string errors;

        for (auto& wp : m_cachedValues) {
            auto error = wp->reload();
            if (!error)
                continue;

            LOG(Log::ERR, "[dynamic-cursors] cached value reload failed: {}", error.value());

            if (!errors.empty())
                errors += '\n';
            errors += std::format("failed parsing `{}`: {}", wp->internal()->name(), error.value());
        }

        if (!errors.empty())
            showError(errors);

        // after reload, activate current shape
        // this also reloads the props from the actual config
        m_shapeRules->activate(g_pHyprRenderer->m_lastCursorData.name);
    });

    // add magnify dispatcher
    HyprlandAPI::addLuaFunction(PHANDLE, "dynamic_cursors", "dsp_magnify", ::luaMagnifyDispatcher);
}

bool CConfigHandler::isEnabled() {
    // make sure the compositor is properly initialized
    return c_enabled->value() && g_pHyprRenderer->m_mostHzMonitor && g_pDynamicCursors;
}

void CConfigHandler::showError(const std::string& err) {
    // we also need to check for queuedDestroy if the config frehsly doesn't error anymore
    if (ErrorOverlay::overlay()->active() && !ErrorOverlay::overlay()->m_queuedDestroy) {
        LOG(Log::ERR, "[dynamic-cursors] not overriding error overlay: {}", err);
        return;
    }

    ErrorOverlay::overlay()->m_queuedDestroy = false;
    ErrorOverlay::overlay()->queueCreate("Your dynamic-cursors config has errors:\n" + err, ErrorOverlay::Colors::ERROR);
}

SP<CBoolValue> CConfigHandler::conf(const char* name, bool def, const char* desc) {
    auto val = makeShared<CBoolValue>(name, desc, def);
    // addConfigValueV2 calls commence() on success. On a name collision (e.g.
    // a stale plugin's values are still registered) it returns false and skips
    // commence(), leaving value() asserting on an unbound CConfigValue. Only
    // commence in that failure case; a second commence on success would
    // rebind and can reset cached variant values such as `mode`.
    if (!HyprlandAPI::addConfigValueV2(PHANDLE, val))
        val->commence();

    return val;
}

SP<CBoolProp> CConfigHandler::prop(const char* name, bool def, const char* desc) {
    auto prop = makeShared<CBoolProp>(conf(name, def, desc));
    m_shapeRules->registerProp(prop);

    return prop;
}

SP<CIntValue> CConfigHandler::conf(const char* name, int def, const char* desc) {
    auto val = makeShared<CIntValue>(name, desc, def);
    // addConfigValueV2 calls commence() on success. On a name collision (e.g.
    // a stale plugin's values are still registered) it returns false and skips
    // commence(), leaving value() asserting on an unbound CConfigValue. Only
    // commence in that failure case; a second commence on success would
    // rebind and can reset cached variant values such as `mode`.
    if (!HyprlandAPI::addConfigValueV2(PHANDLE, val))
        val->commence();

    return val;
}

SP<CIntProp> CConfigHandler::prop(const char* name, int def, const char* desc) {
    auto prop = makeShared<CIntProp>(conf(name, def, desc));
    m_shapeRules->registerProp(prop);

    return prop;
}

SP<CStringValue> CConfigHandler::conf(const char* name, const char* def, const char* desc) {
    auto val = makeShared<CStringValue>(name, desc, std::string{def});
    // addConfigValueV2 calls commence() on success. On a name collision (e.g.
    // a stale plugin's values are still registered) it returns false and skips
    // commence(), leaving value() asserting on an unbound CConfigValue. Only
    // commence in that failure case; a second commence on success would
    // rebind and can reset cached variant values such as `mode`.
    if (!HyprlandAPI::addConfigValueV2(PHANDLE, val))
        val->commence();

    return val;
}

SP<CStringProp> CConfigHandler::prop(const char* name, const char* def, const char* desc) {
    auto prop = makeShared<CStringProp>(conf(name, def, desc));
    m_shapeRules->registerProp(prop);

    return prop;
}

SP<CFloatValue> CConfigHandler::conf(const char* name, float def, const char* desc) {
    auto val = makeShared<CFloatValue>(name, desc, def);
    // addConfigValueV2 calls commence() on success. On a name collision (e.g.
    // a stale plugin's values are still registered) it returns false and skips
    // commence(), leaving value() asserting on an unbound CConfigValue. Only
    // commence in that failure case; a second commence on success would
    // rebind and can reset cached variant values such as `mode`.
    if (!HyprlandAPI::addConfigValueV2(PHANDLE, val))
        val->commence();

    return val;
}

SP<CFloatProp> CConfigHandler::prop(const char* name, float def, const char* desc) {
    auto prop = makeShared<CFloatProp>(conf(name, def, desc));
    m_shapeRules->registerProp(prop);

    return prop;
}

SP<CVariantValue> CConfigHandler::conf(const char* name, const char* def, const char* desc, std::unordered_map<std::string, int> map) {
    auto cached = makeShared<CVariantValue>(name, def, desc, std::move(map));
    auto internal = cached->internal().lock();
    if (!HyprlandAPI::addConfigValueV2(PHANDLE, internal) && internal)
        internal->commence();
    m_cachedValues.push_back(cached);

    return cached;
}

SP<CVariantProp> CConfigHandler::prop(const char* name, const char* def, const char* desc, std::unordered_map<std::string, int> map) {
    auto prop = makeShared<CVariantProp>(conf(name, def, desc, std::move(map)));
    m_shapeRules->registerProp(prop);

    return prop;
}

int luaMagnifyDispatcher(lua_State* L) {
    if (!lua_istable(L, 1))
        return Config::Lua::Bindings::Internal::configError(L, "dsp_magnify: expected a table { duration, size }");

    std::optional<int>   duration;
    std::optional<float> size;

    {
        Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

        lua_getfield(L, 1, "duration");

        if (!lua_isnil(L, -1)) {
            if (!lua_isinteger(L, -1))
                return Config::Lua::Bindings::Internal::configError(L, "dsp_magnify: `duration` must be an integer");

            duration = lua_tointeger(L, -1);
        }
    }

    {
        Hyprutils::Utils::CScopeGuard x([L] { lua_pop(L, 1); });

        lua_getfield(L, 1, "size");

        if (!lua_isnil(L, -1)) {
            if (!lua_isnumber(L, -1))
                return Config::Lua::Bindings::Internal::configError(L, "dsp_magnify: `size` must be a number");

            size = lua_tonumber(L, -1);
        }
    }

    auto dispatch = [](lua_State* L) -> int {
        std::optional<int>   duration;
        std::optional<float> size;

        if (!lua_isnil(L, lua_upvalueindex(1)))
            duration = lua_tointeger(L, lua_upvalueindex(1));
        if (!lua_isnil(L, lua_upvalueindex(2)))
            size = lua_tonumber(L, lua_upvalueindex(2));

        g_pDynamicCursors->dispatchMagnify(duration, size);

        return 0;
    };

    if (duration.has_value())
        lua_pushinteger(L, duration.value());
    else
        lua_pushnil(L);

    if (size.has_value())
        lua_pushnumber(L, size.value());
    else
        lua_pushnil(L);

    lua_pushcclosure(L, dispatch, 2);

    return 1;
}
