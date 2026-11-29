#include <any>    // IWYU pragma: keep
#include <chrono> // IWYU pragma: keep
#include <ranges> // IWYU pragma: keep
#define private public
#include <hyprland/src/pointer/cursor/CursorManager.hpp>
#include <hyprland/src/pointer/PointerManager.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/Compositor.hpp>
#undef private

#include <hyprcursor/hyprcursor.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/protocols/core/Seat.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <climits>
#include <gbm.h>
#include <numbers>

#include "cursor.hpp"
#include "render/renderer.hpp"
#include "config/ConfigManager.hpp"
#include "mode/Mode.hpp"
#include "render/CursorPassElement.hpp"

void tickRaw(SP<CEventLoopTimer> self, void* data) {
    // A fresh compositor start can fire this timer before the Lua config and
    // its plugin values are live (a reload already has them). Skip those ticks
    // instead of calculating with half-initialized state.
    if (!g_pConfigHandler || !g_pDynamicCursors || !Pointer::mgr())
        return;
    if (Config::mgr() && !Config::mgr()->configLoaded())
        return;

    if (g_pConfigHandler->isEnabled())
        g_pDynamicCursors->onTick(Pointer::mgr().get());

    const int TIMEOUT = g_pHyprRenderer && g_pHyprRenderer->m_mostHzMonitor && g_pHyprRenderer->m_mostHzMonitor->m_refreshRate > 0 ? 1000.0 / g_pHyprRenderer->m_mostHzMonitor->m_refreshRate : 16;
    self->updateTimeout(std::chrono::milliseconds(TIMEOUT));
}

CDynamicCursors::CDynamicCursors() {
    this->tick = SP<CEventLoopTimer>(new CEventLoopTimer(std::chrono::microseconds(500), tickRaw, nullptr));
    g_pEventLoopManager->addTimer(this->tick);

    // Debug-only: exercise a sequence of shape changes so morph frames can be
    // verified in a nested session without touching a real cursor.
    if (std::getenv("DC_MORPH_TEST")) {
        morphTestTimer = SP<CEventLoopTimer>(new CEventLoopTimer(std::chrono::milliseconds(900), [](SP<CEventLoopTimer> self, void*) {
            static int step = 0;
            if (!g_pDynamicCursors) {
                g_pEventLoopManager->removeTimer(self);
                return;
            }
            if (step == 0)
                g_pDynamicCursors->debugMorphShape("left_ptr");
            else if (step == 1)
                g_pDynamicCursors->debugMorphShape("pointer");
            else if (step == 2)
                g_pDynamicCursors->debugMorphShape("text");
            else {
                g_pEventLoopManager->removeTimer(self);
                return;
            }
            ++step;
            self->updateTimeout(std::chrono::milliseconds(900));
        },
                                                             nullptr));
        g_pEventLoopManager->addTimer(morphTestTimer);
    }
}

CDynamicCursors::~CDynamicCursors() {
    // stop and deallocate timers
    g_pEventLoopManager->removeTimer(this->tick);
    this->tick.reset();
    if (morphTestTimer) {
        g_pEventLoopManager->removeTimer(morphTestTimer);
        morphTestTimer.reset();
    }

    // release software locks
    if (zoomSoftware) {
        Pointer::mgr()->unlockSoftwareAll();
        zoomSoftware = false;
    }
    if (morphSoftware) {
        Pointer::mgr()->unlockSoftwareAll();
        morphSoftware = false;
    }
}

/*
Reimplements rendering of the software cursor.
Is also largely identical to hyprlands impl, but uses our custom rendering to rotate the cursor.
*/
void CDynamicCursors::renderSoftware(Pointer::CPointerManager* pointers, Render::CRenderContext& ctx, PHLMONITOR pMonitor, const Time::steady_tp& now, CRegion& damage,
                                     std::optional<Vector2D> overridePos, bool screencopy, bool forceRender) {
    if (!pointers->hasCursor())
        return;

    auto state = pointers->stateFor(pMonitor);
    auto zoom  = resultShown.scale;

    if (!state->hardwareFailed && state->softwareLocks == 0 && !screencopy) {
        if (pointers->m_currentCursorImage.surface)
            pointers->m_currentCursorImage.surface->resource()->frame(now);

        return;
    }

    // don't render cursor on screencopy if using sw cursors
    // otherwise we draw the cursor again for screencopy when using sw cursors
    // unless this is toplevel capture and we *actually* have to force render cursors
    if (screencopy && !forceRender && (state->hardwareFailed || state->softwareLocks != 0))
        return;

    auto box = state->box.copy();
    if (overridePos.has_value()) {
        box.x = overridePos->x;
        box.y = overridePos->y;

        box.translate(-pointers->m_currentCursorImage.hotspot);
    }

    auto texture   = pointers->getCurrentCursorTexture();
    bool nearest   = false;
    bool usingMorph = morph.active();

    if (zoom > 1 || usingMorph) {
        // this first has to undo the hotspot transform from getCursorBoxGlobal
        box.x += pointers->m_currentCursorImage.hotspot.x;
        box.y += pointers->m_currentCursorImage.hotspot.y;

        if (usingMorph) {
            // a freshly rasterized morph frame replaces the theme texture
            texture  = morph.getTexture();
            auto buf = morph.getBuffer();
            if (buf) {
                box.x -= (buf->m_hotspot.x / buf->size.x) * pointers->m_currentCursorImage.size.x * zoom;
                box.y -= (buf->m_hotspot.y / buf->size.y) * pointers->m_currentCursorImage.size.y * zoom;
            }
        } else {
            auto high = highres.getTexture();

            if (high) {
                texture  = high;
                auto buf = highres.getBuffer();

                // we calculate a more accurate hotspot location if we have bigger shapes
                box.x -= (buf->m_hotspot.x / buf->size.x) * pointers->m_currentCursorImage.size.x * zoom;
                box.y -= (buf->m_hotspot.y / buf->size.y) * pointers->m_currentCursorImage.size.y * zoom;

                // only use nearest-neighbour if magnifying over size
                nearest = CONFIG(highresNearest) == 2 && pointers->m_currentCursorImage.size.x * zoom > buf->size.x;

            } else {
                box.x -= pointers->m_currentCursorImage.hotspot.x * zoom;
                box.y -= pointers->m_currentCursorImage.hotspot.y * zoom;

                nearest = CONFIG(highresNearest);
            }
        }
    }

    if (!texture)
        return;

    box.w *= zoom;
    box.h *= zoom;

    if (box.intersection(CBox{{}, {pMonitor->m_size}}).empty())
        return;

    box.scale(pMonitor->m_scale);
    box.x = std::round(box.x);
    box.y = std::round(box.y);

    // we rotate the cursor by our calculated amount
    box.rot = resultShown.rotation;

    CCursorPassElement::SRenderData data;
    data.tex = texture;
    data.box = box;

    data.hotspot          = pointers->m_currentCursorImage.hotspot * state->monitor->m_scale * zoom;
    data.nearest          = nearest;
    data.stretchAngle     = resultShown.stretch.angle;
    data.stretchMagnitude = resultShown.stretch.magnitude;

    g_pHyprRenderer->addPassElement(ctx, makeUnique<CCursorPassElement>(std::move(data)));

    if (pointers->m_currentCursorImage.surface)
        pointers->m_currentCursorImage.surface->resource()->frame(now);
}

/*
This function implements damaging the screen such that the software cursor is drawn.
It is largely identical to hyprlands implementation, but expands the damage region, to accommodate various rotations.
*/
void CDynamicCursors::damageSoftware(Pointer::CPointerManager* pointers) {

    // we damage a padding of the diagonal around the hotspot, to accommodate for all possible hotspots and rotations
    auto     zoom     = resultShown.scale;
    Vector2D size     = pointers->m_currentCursorImage.size / pointers->m_currentCursorImage.scale * zoom;
    int      diagonal = size.size();
    Vector2D padding  = {diagonal, diagonal};

    CBox b = CBox{pointers->m_pointerPos, size + (padding * 2)}.translate(-(pointers->m_currentCursorImage.hotspot * zoom + padding));

    static auto PNOHW = CConfigValue<Config::INTEGER>("cursor:no_hardware_cursors");

    for (auto& mw : pointers->m_monitorStates) {
        if (mw->monitor.expired())
            continue;

        if ((mw->softwareLocks > 0 || mw->hardwareFailed || *PNOHW) && b.overlaps({mw->monitor->m_position, mw->monitor->m_size})) {
            g_pHyprRenderer->damageBox(b, mw->monitor->shouldSkipScheduleFrameOnMouseEvent());
            break;
        }
    }
}

/*
This function reimplements the hardware cursor buffer drawing.
It is largely copied from hyprland, but adjusted to allow the cursor to be rotated.
*/
SP<Aquamarine::IBuffer> CDynamicCursors::renderHardware(Pointer::CPointerManager* pointers, SP<Pointer::CPointerManager::SMonitorPointerState> state,
                                                        SP<Render::ITexture> texture) {
    if (g_pHyprRenderer->context().active())
        return nullptr;

    auto output = state->monitor->m_output;

    auto maxSize = output->cursorPlaneSize();
    auto zoom    = resultShown.scale;

    auto cursorSize     = pointers->m_currentCursorImage.size * zoom;
    int  cursorDiagonal = cursorSize.size();
    auto cursorPadding  = Vector2D{cursorDiagonal, cursorDiagonal};
    auto targetSize     = cursorSize + cursorPadding * 2;

    if (maxSize == Vector2D{})
        return nullptr;

    if (maxSize != Vector2D{-1, -1}) {
        if (targetSize.x > maxSize.x || targetSize.y > maxSize.y) {
            LOG(Log::TRACE, "hardware cursor too big! {} > {}", pointers->m_currentCursorImage.size, maxSize);
            return nullptr;
        }
    } else {
        maxSize = targetSize;
        if (maxSize.x < 16 || maxSize.y < 16)
            maxSize = {16, 16}; // fix some annoying crashes in nest
    }

    if (!state->monitor->m_cursorSwapchain || maxSize != state->monitor->m_cursorSwapchain->currentOptions().size ||
        state->monitor->m_cursorSwapchain->currentOptions().length != 3) {

        if (!state->monitor->m_cursorSwapchain) {
            auto backend = state->monitor->m_output->getBackend();
            auto primary = backend->getPrimary();

            state->monitor->m_cursorSwapchain = Aquamarine::CSwapchain::create(state->monitor->m_output->getBackend()->preferredAllocator(), primary ? primary.lock() : backend);
        }

        auto options = state->monitor->m_cursorSwapchain->currentOptions();
        options.size = maxSize;
        // we still have to create a triple buffering swapchain, as we seem to be running into some sort of race condition
        // or something. I'll continue debugging this when I find some energy again, I've spent too much time here already.
        options.length   = 3;
        options.scanout  = true;
        options.cursor   = true;
        options.multigpu = state->monitor->m_output->getBackend()->preferredAllocator()->drmFD() != g_pCompositor->m_drm.fd;
        // We do not set the format. If it's unset (DRM_FORMAT_INVALID) then the swapchain will pick for us,
        // but if it's set, we don't wanna change it.

        if (!state->monitor->m_cursorSwapchain->reconfigure(options)) {
            LOG(Log::TRACE, "Failed to reconfigure cursor swapchain");
            return nullptr;
        }
    }

    // if we already rendered the cursor, revert the swapchain to avoid rendering the cursor over
    // the current front buffer
    // this flag will be reset in the preRender hook, so when we commit this buffer to KMS
    // see https://github.com/hyprwm/Hyprland/commit/4c3b03516209a49244a8f044143c1162752b8a7a
    // this is however still not enough, see above
    if (state->cursorRendered)
        state->monitor->m_cursorSwapchain->rollback();

    state->cursorRendered = true;

    auto buf = state->monitor->m_cursorSwapchain->next(nullptr);
    if (!buf) {
        LOG(Log::TRACE, "Failed to acquire a buffer from the cursor swapchain");
        return nullptr;
    }

    CRegion damage = {0, 0, INT16_MAX, INT16_MAX};

    auto RBO = g_pHyprRenderer->getOrCreateRenderbuffer(buf, state->monitor->m_cursorSwapchain->currentOptions().format);

    // we just fail if we cannot create a render buffer, this will force hl to render software cursors, which we support
    if (!RBO)
        return nullptr;

    RBO->bind();
    auto FB = RBO->getFB();

    CRegion damageRegion = {0, 0, INT_MAX, INT_MAX};

    FB->setImageDescription(state->monitor->m_imageDescription);
    if (!g_pHyprRenderer->beginFullFakeRender(state->monitor.lock(), damageRegion, RBO->getFB()))
        return nullptr;

    auto& ctx         = g_pHyprRenderer->context();
    ctx.m_data.fbSize = FB->m_size;
    g_pHyprRenderer->setProjectionType(ctx, Render::RPT_FB);
    ctx.m_data.transformDamage = true;
    g_pHyprRenderer->startRenderPass(ctx);

    if (CONFIG(hwDebug))
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor{rand() / float(RAND_MAX), rand() / float(RAND_MAX), rand() / float(RAND_MAX), 1.F}});
    else
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{{0.F, 0.F, 0.F, 0.F}});

    CBox   xbox      = {cursorPadding, Vector2D{Pointer::mgr()->m_currentCursorImage.size / Pointer::mgr()->m_currentCursorImage.scale * state->monitor->m_scale * zoom}.round()};
    Mat3x3 transform = toTransform(xbox, resultShown.rotation, Pointer::mgr()->m_currentCursorImage.hotspot * state->monitor->m_scale * zoom, resultShown.stretch.angle,
                                   resultShown.stretch.magnitude);

    drawCursor(ctx, transform, texture, xbox, damageRegion, zoom > 1 && CONFIG(highresNearest));

    g_pHyprRenderer->endRender();

    return buf;
}

/*
Implements the hardware cursor setting.
It is also mostly the same as stock hyprland, but with the hotspot translated more into the middle.
*/
bool CDynamicCursors::setHardware(Pointer::CPointerManager* pointers, SP<Pointer::CPointerManager::SMonitorPointerState> state, SP<Aquamarine::IBuffer> buf) {
    if (!(state->monitor->m_output->getBackend()->capabilities() & Aquamarine::IBackendImplementation::eBackendCapabilities::AQ_BACKEND_CAPABILITY_POINTER))
        return false;

    if (!state->monitor->m_cursorSwapchain)
        return false;

    // we need to transform the hotspot manually as we need to indent it by the padding
    int      diagonal = pointers->m_currentCursorImage.size.size();
    Vector2D padding  = {diagonal, diagonal};

    const auto HOTSPOT = CBox{((pointers->m_currentCursorImage.hotspot * state->monitor->m_scale) + padding) * resultShown.scale, {0, 0}}
                             .transform(Math::wlTransformToHyprutils(Math::invertTransform(state->monitor->m_transform)),
                                        state->monitor->m_cursorSwapchain->currentOptions().size.x, state->monitor->m_cursorSwapchain->currentOptions().size.y)
                             .pos();

    LOG(Log::TRACE, "[pointer] hw transformed hotspot for {}: {}", state->monitor->m_name, HOTSPOT);

    if (!state->monitor->m_output->setCursor(buf, HOTSPOT))
        return false;

    state->cursorFrontBuffer = buf;

    if (!state->monitor->shouldSkipScheduleFrameOnMouseEvent())
        state->monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_CURSOR_SHAPE);

    state->monitor->m_scanoutNeedsCursorUpdate = true;

    return true;
}

/*
Handles cursor move events.
*/
void CDynamicCursors::onCursorMoved(Pointer::CPointerManager* pointers) {
    if (!pointers->hasCursor())
        return;

    const auto CURSORBOX = pointers->getCursorBoxGlobal();
    bool       recalc    = false;

    for (auto& m : State::monitorState()->monitors()) {
        auto state = pointers->stateFor(m);

        state->box = pointers->getCursorBoxLogicalForMonitor(state->monitor.lock());

        auto CROSSES = !m->logicalBox().intersection(CURSORBOX).empty();

        if (!CROSSES && state->cursorFrontBuffer) {
            LOG(Log::TRACE, "onCursorMoved for output {}: cursor left the viewport, removing it from the backend", m->m_name);
            pointers->setHWCursorBuffer(state, nullptr);
            continue;
        } else if (CROSSES && !state->cursorFrontBuffer) {
            LOG(Log::TRACE, "onCursorMoved for output {}: cursor entered the output, but no front buffer, forcing recalc", m->m_name);
            recalc = true;
        }

        if (!state->entered)
            continue;

        Hyprutils::Utils::CScopeGuard x([m] { m->onCursorMovedOnMonitor(); });

        if (state->hardwareFailed)
            continue;

        const auto CURSORPOS = pointers->getCursorPosForMonitor(m);
        m->m_output->moveCursor(CURSORPOS);

        state->monitor->m_scanoutNeedsCursorUpdate = true;
    }

    if (recalc)
        pointers->updateCursorBackend();

    // ignore warp
    if (!isMove && CONFIG(ignoreWarps)) {
        auto mode = this->currentMode();
        if (mode)
            mode->warp(lastPos, pointers->m_pointerPos);

        if (CONFIG(shakeEnabled))
            shake.warp(lastPos, pointers->m_pointerPos);
    }

    calculate(MOVE);

    isMove  = false;
    lastPos = pointers->m_pointerPos;
}

void CDynamicCursors::setShape(const std::string& shape) {
    // The cursor shape can be requested before Hyprland finished setting up
    // its Lua state. Calling a plugin Lua function then crashes the compositor.
    // Shape rules are irrelevant until the config is loaded anyway.
    if (Config::mgr() && Config::mgr()->configLoaded())
        g_pConfigHandler->m_shapeRules->activate(shape);
    highres.loadShape(shape);
    morph.onShape(shape);

    // morph frames are drawn by our software pass, so force software cursors
    // for the duration of the transition
    if (morph.pending() && !morphSoftware && Pointer::mgr()) {
        Pointer::mgr()->lockSoftwareAll();
        morphSoftware = true;
    }
}

void CDynamicCursors::unsetShape() {
    setShape("clientside");
}

void CDynamicCursors::updateTheme() {
    highres.update();
}

/*
Handle cursor tick events.
*/
void CDynamicCursors::debugMorphShape(const std::string& shape) {
    morph.onShape(shape);
    if (morph.pending() && !morphSoftware && Pointer::mgr()) {
        Pointer::mgr()->lockSoftwareAll();
        morphSoftware = true;
    }
}

void CDynamicCursors::onTick(Pointer::CPointerManager* pointers) {
    morph.onTick(pointers, resultShown.scale);

    if (morphSoftware && !morph.pending() && !morph.active()) {
        Pointer::mgr()->unlockSoftwareAll();
        morphSoftware = false;
    }

    calculate(TICK);
}

IMode* CDynamicCursors::currentMode() {
    // Read the mode straight from the config instead of the cached variant
    // property. The cached value can stay at its constructor default (tilt)
    // even while `hyprctl getoption` reports the configured value.
    static auto PMODE = CConfigValue<Config::STRING>("plugin:dynamic-cursors:mode");

    Config::STRING mode = PMODE.good() ? *PMODE : Config::STRING{"tilt"};
    if (mode == "stretch")
        return &stretch;
    if (mode == "rotate")
        return &rotate;
    if (mode == "tilt")
        return &tilt;
    return nullptr;
}

void CDynamicCursors::calculate(EModeUpdate type) {
    // Ticks can run while the compositor is still bringing up its input and
    // monitor state. bail out rather than dereferencing a null manager.
    if (!Pointer::mgr() || !g_pHyprRenderer || !g_pHyprRenderer->m_mostHzMonitor || !State::monitorState())
        return;

    IMode* mode = currentMode();

    // calculate angle and zoom
    if (mode) {
        // reset mode if it has changed
        if (mode != lastMode) {
            std::fprintf(stderr, "[dc] calc this=%p mode=%p vptr=%p last=%p\n", (void*)this, (void*)mode, *(void**)mode, (void*)lastMode);
            mode->reset();
        }

        if (mode->strategy() == type)
            resultMode = mode->update(Pointer::mgr()->m_pointerPos);
    } else
        resultMode = SModeResult();

    lastMode = mode;

    if (CONFIG(shakeEnabled)) {
        if (type == TICK)
            resultShake = shake.update(Pointer::mgr()->m_pointerPos);

        // reset mode results if shaking
        if (resultShake > 1 && !CONFIG(shakeEffects))
            resultMode = SModeResult();
    } else
        resultShake = 1;

    auto result = resultMode;
    result.scale *= resultShake;

    if (resultShown.hasDifference(&result, CONFIG(threshold) * (std::numbers::pi / 180.0), 0.01, 0.01)) {
        resultShown = result;
        resultShown.clamp(CONFIG(threshold) * (std::numbers::pi / 180.0), 0.01, 0.01); // clamp low values so it is rendered pixel-perfectly when no effect

        // lock software cursors if zooming
        if (resultShown.scale > 1) {
            if (!zoomSoftware) {
                Pointer::mgr()->lockSoftwareAll();
                zoomSoftware = true;
            }
        } else {
            if (zoomSoftware) {
                // damage so it is cleared properly
                Pointer::mgr()->damageIfSoftware();

                Pointer::mgr()->unlockSoftwareAll();
                zoomSoftware = false;
            }
        }

        // damage software and change hardware cursor shape
        Pointer::mgr()->damageIfSoftware();

        bool entered = false;

        for (auto& m : State::monitorState()->monitors()) {
            auto state = Pointer::mgr()->stateFor(m);
            // During startup the pointer manager may not have a state for a
            // monitor that already exists in monitor state.
            if (!state)
                continue;

            if (state->entered)
                entered = true;
            if (state->hardwareFailed || !state->entered)
                continue;

            Pointer::mgr()->attemptHardwareCursor(state);
        }

        // there should always be one monitor entered
        // this fixes an issue where the cursor shape would not properly update after change
        if (!entered) {
            LOG(Log::INFO, "[dynamic-cursors] updating because none entered");
            Pointer::mgr()->recheckEnteredOutputs();
            Pointer::mgr()->updateCursorBackend();
        }
    }
}

void CDynamicCursors::setMove() {
    isMove = true;
}

void CDynamicCursors::dispatchMagnify(std::optional<int> duration, std::optional<float> size) {
    if (!CONFIG(shakeEnabled))
        return;

    shake.force(duration, size);
}
