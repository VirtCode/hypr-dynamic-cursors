#include <hyprgraphics/color/Color.hpp>
#include <hyprland/src/helpers/memory/Memory.hpp>
#include <hyprland/src/plugins/HookSystem.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/pointer/cursor/CursorManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/helpers/time/Time.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprutils/memory/UniquePtr.hpp>
#include <hyprutils/string/String.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <dlfcn.h>

#include "globals.hpp"
#include "cursor.hpp"
#include "config/ConfigManager.hpp"

typedef void (*origRenderSoftwareCursorsFor)(void*, Render::CRenderContext&, PHLMONITOR, const Time::steady_tp&, CRegion&, std::optional<Vector2D>, bool, bool);
inline CFunctionHook* g_pRenderSoftwareCursorsForHook = nullptr;
void hkRenderSoftwareCursorsFor(void* thisptr, Render::CRenderContext& ctx, PHLMONITOR pMonitor, const Time::steady_tp& now, CRegion& damage, std::optional<Vector2D> overridePos,
                                bool screencopy, bool forceRender) {
    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->renderSoftware((Pointer::CPointerManager*)thisptr, ctx, pMonitor, now, damage, overridePos, screencopy, forceRender);
    else
        (*(origRenderSoftwareCursorsFor)g_pRenderSoftwareCursorsForHook->m_original)(thisptr, ctx, pMonitor, now, damage, overridePos, screencopy, forceRender);
}

typedef void (*origDamageIfSoftware)(void*);
inline CFunctionHook* g_pDamageIfSoftwareHook = nullptr;
void                  hkDamageIfSoftware(void* thisptr) {
    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->damageSoftware((Pointer::CPointerManager*)thisptr);
    else
        (*(origDamageIfSoftware)g_pDamageIfSoftwareHook->m_original)(thisptr);
}

typedef SP<Aquamarine::IBuffer> (*origRenderHWCursorBuffer)(void*, SP<Pointer::CPointerManager::SMonitorPointerState>, SP<Render::ITexture>);
inline CFunctionHook*   g_pRenderHWCursorBufferHook = nullptr;
SP<Aquamarine::IBuffer> hkRenderHWCursorBuffer(void* thisptr, SP<Pointer::CPointerManager::SMonitorPointerState> state, SP<Render::ITexture> texture) {
    if (g_pConfigHandler->isEnabled())
        return g_pDynamicCursors->renderHardware((Pointer::CPointerManager*)thisptr, state, texture);
    else
        return (*(origRenderHWCursorBuffer)g_pRenderHWCursorBufferHook->m_original)(thisptr, state, texture);
}

typedef bool (*origSetHWCursorBuffer)(void*, SP<Pointer::CPointerManager::SMonitorPointerState>, SP<Aquamarine::IBuffer>);
inline CFunctionHook* g_pSetHWCursorBufferHook = nullptr;
bool                  hkSetHWCursorBuffer(void* thisptr, SP<Pointer::CPointerManager::SMonitorPointerState> state, SP<Aquamarine::IBuffer> buffer) {
    if (g_pConfigHandler->isEnabled())
        return g_pDynamicCursors->setHardware((Pointer::CPointerManager*)thisptr, state, buffer);
    else
        return (*(origSetHWCursorBuffer)g_pSetHWCursorBufferHook->m_original)(thisptr, state, buffer);
}

typedef void (*origOnCursorMoved)(void*);
inline CFunctionHook* g_pOnCursorMovedHook = nullptr;
void                  hkOnCursorMoved(void* thisptr) {
    if (g_pConfigHandler->isEnabled())
        return g_pDynamicCursors->onCursorMoved((Pointer::CPointerManager*)thisptr);
    else
        return (*(origOnCursorMoved)g_pOnCursorMovedHook->m_original)(thisptr);
}

typedef void (*origSetCursorFromName)(void*, const std::string& name);
inline CFunctionHook* g_pSetCursorFromNameHook = nullptr;
void                  hkSetCursorFromName(void* thisptr, const std::string& name) {
    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->setShape(name);
    (*(origSetCursorFromName)g_pSetCursorFromNameHook->m_original)(thisptr, name);
}

typedef void (*origSetCursorSurface)(void*, SP<Desktop::View::CWLSurface>, const Vector2D&);
inline CFunctionHook* g_pSetCursorSurfaceHook = nullptr;
void                  hkSetCursorSurface(void* thisptr, SP<Desktop::View::CWLSurface> surf, const Vector2D& hotspot) {
    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->unsetShape();
    (*(origSetCursorSurface)g_pSetCursorSurfaceHook->m_original)(thisptr, surf, hotspot);
}

typedef void (*origMove)(void*, const Vector2D&);
inline CFunctionHook* g_pMoveHook = nullptr;
void                  hkMove(void* thisptr, const Vector2D& deltaLogical) {
    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->setMove();
    (*(origMove)g_pMoveHook->m_original)(thisptr, deltaLogical);
}

typedef void (*origOnMouseButton)(void*, IPointer::SButtonEvent, SP<IPointer>);
inline CFunctionHook* g_pOnMouseButtonHook = nullptr;
void                  hkOnMouseButton(void* thisptr, IPointer::SButtonEvent event, SP<IPointer> device) {
    if (g_pConfigHandler->isEnabled() && g_pDynamicCursors)
        g_pDynamicCursors->onButton(event);
    (*(origOnMouseButton)g_pOnMouseButtonHook->m_original)(thisptr, event, device);
}

typedef void (*origUpdateTheme)(void*);
inline CFunctionHook* g_pUpdateThemeHook = nullptr;
void                  hkUpdateTheme(void* thisptr) {
    (*(origUpdateTheme)g_pUpdateThemeHook->m_original)(thisptr);
    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->updateTheme();
}

// takes a member function pointer and returns the function address
// will throw an exception if the supplied function is virtual
// see https://itanium-cxx-abi.github.io/cxx-abi/abi.html#member-function-pointers
template <typename T>
void* pmf_address(T pmf) {
    struct PMF {
        uintptr_t ptr;
        ptrdiff_t adj;
    };

    static_assert(std::is_member_function_pointer_v<T>, "must be member function pointer");
    static_assert(sizeof(T) == sizeof(PMF), "sanity check: not itanium pmf representation?");

    auto representation = std::bit_cast<PMF>(pmf);

    // if it is a virtual function, it would be a vtable offset + 1, so this would catch it
    if (representation.ptr & 0x01) {
        LOG(Log::ERR, "[dynamic-cursors] aborting hook on virtual function pointer");
        throw std::runtime_error("unexpected virtual function, are you up-to-date?");
    }

    return (void*)representation.ptr;
}

/*
 * hooks a function hook, given a function address `target` and its symbol `signature` when compiled against libstdc++
 * the symbol is only used when compiled against libstdc++ to check that the function signature has not changed, on other libc++ impls it is ignored
 *
 * the target address is intended to stem from a function pointer, the benefit of which is that it doesn't compile if the function isn't found
 * (signature validation which is equally as important is still only done at load however)
 * to hook member functions, refer to `pmf_address` above
 */
CFunctionHook* hook(void* target, std::string signature, void* handler) {
    LOG(Log::INFO, "[dynamic-cursors] starting to hook for {} at {:p}", signature, target);

    Dl_info info = {};
    if (!dladdr(target, &info)) {
        LOG(Log::ERR, "[dynamic-cursors] aborting hook without associated symbol");
        throw std::runtime_error("symbol not available, are you up-to-date?");
    }

// when using libstdc++, we check that the symbol is the one we expect
// this makes sure that the function signature has not changed without us noticing
#ifdef __GLIBCXX__
    if (signature != info.dli_sname) {
        LOG(Log::ERR, "[dynamic-cursors] aborting hook, function symbol changed to {}", info.dli_sname);
        throw std::runtime_error("unexpected function signature, are you up-to-date?");
    }
#else
    LOG(Log::INFO, "[dynamic-cursors] unchecked symbol compiled against unknown libc++ is {}", info.dli_sname);
    LOG(Log::WARN, "[dynamic-cursors] hooking on unknown libc++, signatures are not checked, this might crash");
#endif

    auto hook = HyprlandAPI::createFunctionHook(PHANDLE, target, handler);

    LOG(Log::INFO, "[dynamic-cursors] checks passed, actually hooking");
    if (!hook->hook()) {
        LOG(Log::ERR, "[dynamic-cursors] could not hook, hooking failed");
        throw std::runtime_error("hooking failed, are you on x86_64?");
    }

    return hook;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    // check that header version aligns with running version
    const std::string COMPOSITOR_HASH = __hyprland_api_get_hash();
    const std::string CLIENT_HASH     = __hyprland_api_get_client_hash();
    if (COMPOSITOR_HASH != CLIENT_HASH) {
        HyprlandAPI::addNotification(PHANDLE, "[dynamic-cursors] failed to load, version mismatch!", CHyprColor{1.0, 0.2, 0.2, 1.0}, 10000);
        throw std::runtime_error(std::format("version mismatch, built against: {}, running compositor: {}", CLIENT_HASH, COMPOSITOR_HASH));
    }

    // setup config
    g_pConfigHandler = makeUnique<CConfigHandler>();
    HyprlandAPI::reloadConfig();

    // init things
    g_pDynamicCursors = makeUnique<CDynamicCursors>();

    // try hooking
    try {
        // clang-format off
        g_pRenderSoftwareCursorsForHook = hook(
            pmf_address(&Pointer::CPointerManager::renderSoftwareCursorsFor),
            "_ZN7Pointer15CPointerManager24renderSoftwareCursorsForERN6Render14CRenderContextEN9Hyprutils6Memory14CSharedPointerIN7Monitor8CMonitorEEERKNSt6chrono10time_pointINSA_3_V212steady_clockENSA_8durationIlSt5ratioILl1ELl1000000000EEEEEERNS4_4Math7CRegionESt8optionalINSL_8Vector2DEEbb",
            (void*) &hkRenderSoftwareCursorsFor
        );
        g_pDamageIfSoftwareHook = hook(
            pmf_address(&Pointer::CPointerManager::damageIfSoftware),
            "_ZN7Pointer15CPointerManager16damageIfSoftwareEv",
            (void*) &hkDamageIfSoftware
        );
        g_pRenderHWCursorBufferHook = hook(
            pmf_address(&Pointer::CPointerManager::renderHWCursorBuffer),
            "_ZN7Pointer15CPointerManager20renderHWCursorBufferEN9Hyprutils6Memory14CSharedPointerINS0_20SMonitorPointerStateEEENS3_IN6Render8ITextureEEE",
            (void*) &hkRenderHWCursorBuffer
        );
        g_pSetHWCursorBufferHook = hook(
            pmf_address(&Pointer::CPointerManager::setHWCursorBuffer),
            "_ZN7Pointer15CPointerManager17setHWCursorBufferEN9Hyprutils6Memory14CSharedPointerINS0_20SMonitorPointerStateEEENS3_IN10Aquamarine7IBufferEEE",
            (void*) &hkSetHWCursorBuffer
        );
        g_pOnCursorMovedHook = hook(
            pmf_address(&Pointer::CPointerManager::onCursorMoved),
            "_ZN7Pointer15CPointerManager13onCursorMovedEv",
            (void*) &hkOnCursorMoved
        );
        g_pMoveHook = hook(
            pmf_address(&Pointer::CPointerManager::move),
            "_ZN7Pointer15CPointerManager4moveERKN9Hyprutils4Math8Vector2DE",
            (void*) &hkMove
        );
        g_pOnMouseButtonHook = hook(
            pmf_address(&CInputManager::onMouseButton),
            "_ZN13CInputManager13onMouseButtonEN8IPointer12SButtonEventEN9Hyprutils6Memory14CSharedPointerIS0_EE",
            (void*) &hkOnMouseButton
        );

        g_pSetCursorFromNameHook = hook(
            pmf_address(&Pointer::Cursor::CCursorManager::setCursorFromName),
            "_ZN7Pointer6Cursor14CCursorManager17setCursorFromNameERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE",
            (void*) &hkSetCursorFromName
        );
        g_pSetCursorSurfaceHook = hook(
            pmf_address(&Pointer::Cursor::CCursorManager::setCursorSurface),
            "_ZN7Pointer6Cursor14CCursorManager16setCursorSurfaceEN9Hyprutils6Memory14CSharedPointerIN7Desktop4View10CWLSurfaceEEERKNS2_4Math8Vector2DE",
            (void*) &hkSetCursorSurface
        );
        g_pUpdateThemeHook = hook(
            pmf_address(&Pointer::Cursor::CCursorManager::updateTheme),
            "_ZN7Pointer6Cursor14CCursorManager11updateThemeEv",
            (void*) &hkUpdateTheme
        );
        // clang-format on
    } catch (std::exception& e) {
        LOG(Log::ERR, "[dynamic-cursors] failed to hook, {}", e.what());
        HyprlandAPI::addNotification(PHANDLE, std::format("[dynamic-cursors] cannot load, {}", e.what()), CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
        throw e;
    } catch (...) {
        LOG(Log::ERR, "[dynamic-cursors] failed to hook for unknown reason");
        HyprlandAPI::addNotification(PHANDLE, "[dynamic-cursors] cannot load, unknown error with hooks!", CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
        throw std::runtime_error("hooks failed for unknown reason");
    }

    return {"dynamic-cursors", "a plugin to make your hyprland cursor more realistic, also adds shake to find", "Virt", "0.1"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    // Stop the timer and cursor state before destroying config values. The old
    // exit path left both alive, so a config reload could destroy weak cached
    // values while ticks/listeners still referenced them.
    if (g_pDynamicCursors)
        g_pDynamicCursors.reset();
    if (g_pConfigHandler)
        g_pConfigHandler.reset();

    // remove our pass elements because otherwise they can outlive the plugin
    g_pHyprRenderer->context().m_pass.removeAllOfType("CCursorPassElement");
}

// Do NOT change this function.
APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}
