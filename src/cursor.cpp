#include <any>    // IWYU pragma: keep
#include <array>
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
    if (!state)
        return;

    auto& image      = pointers->cursorImageForMonitor(pMonitor);
    auto  zoom       = resultShown.scale;
    auto  logicalSize = image.logicalSize();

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
    box.w   = logicalSize.x;
    box.h   = logicalSize.y;
    if (overridePos.has_value()) {
        box.x = overridePos->x;
        box.y = overridePos->y;

        box.translate(-image.hotspot);
    }

    auto texture        = pointers->cursorTextureForImage(image);
    bool nearest        = false;
    bool usingMorph     = morph.active();
    bool usingPress     = resultShown.press.angle > 0.002;
    auto  logicalHotspot = image.hotspot * zoom;

    if (zoom > 1 || usingMorph || usingPress) {
        // this first has to undo the hotspot transform from getCursorBoxGlobal
        box.x += image.hotspot.x;
        box.y += image.hotspot.y;

        if (usingMorph) {
            // a freshly rasterized morph frame replaces the theme texture
            texture        = morph.getTexture();
            logicalHotspot = morph.getHotspot() * logicalSize * zoom;
            box.x -= logicalHotspot.x;
            box.y -= logicalHotspot.y;
        } else {
            auto high = highres.getTexture();

            if (high) {
                texture  = high;
                auto buf = highres.getBuffer();

                // we calculate a more accurate hotspot location if we have bigger shapes
                logicalHotspot = Vector2D{buf->m_hotspot.x / buf->size.x, buf->m_hotspot.y / buf->size.y} * logicalSize * zoom;
                box.x -= logicalHotspot.x;
                box.y -= logicalHotspot.y;

                // only use nearest-neighbour if magnifying over size
                nearest = CONFIG(highresNearest) == 2 && logicalSize.x * zoom > buf->size.x;

            } else {
                box.x -= image.hotspot.x * zoom;
                box.y -= image.hotspot.y * zoom;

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

    data.hotspot          = logicalHotspot * pMonitor->m_scale;
    data.nearest          = nearest;
    data.stretchAngle     = resultShown.stretch.angle;
    data.stretchMagnitude = resultShown.stretch.magnitude;
    data.pressAngle       = resultShown.press.angle;
    data.pressDistance    = resultShown.press.distance;

    g_pHyprRenderer->addPassElement(ctx, makeUnique<CCursorPassElement>(std::move(data)));

    if (!screencopy) {
        const auto localPos  = pointers->m_pointerPos - pMonitor->m_position;
        const auto size      = logicalSize * zoom;
        const auto diagonal  = size.size();
        const auto padding   = Vector2D{diagonal, diagonal};
        state->swRenderedBox = CBox{localPos, size + padding * 2}.translate(-(logicalHotspot + padding));
        state->swRendered    = true;
    }

    if (pointers->m_currentCursorImage.surface)
        pointers->m_currentCursorImage.surface->resource()->frame(now);
}

/*
This function implements damaging the screen such that the software cursor is drawn.
It is largely identical to hyprlands implementation, but expands the damage region, to accommodate various rotations.
*/
void CDynamicCursors::damageSoftware(Pointer::CPointerManager* pointers) {
    for (auto& state : pointers->m_monitorStates) {
        if (state->monitor.expired())
            continue;

        if (state->softwareLocks > 0 || state->hardwareFailed || state->monitor->shouldUseSoftwareCursors()) {
            CBox box = state->swRendered ? state->swRenderedBox : state->box;
            if (!state->swRendered) {
                const auto padding = std::max(box.w, box.h);
                box.x -= padding;
                box.y -= padding;
                box.w += padding * 2;
                box.h += padding * 2;
            }
            g_pHyprRenderer->damageBox(box, state->monitor->shouldSkipScheduleFrameOnMouseEvent());
        }
    }
}

CDynamicCursors::SHardwareCursorLayout CDynamicCursors::hardwareCursorLayout(Pointer::CPointerManager* pointers, SP<Pointer::CPointerManager::SMonitorPointerState> state) {
    SHardwareCursorLayout layout;
    if (!state || state->monitor.expired() || !state->monitor->m_output)
        return layout;

    auto& image      = pointers->cursorImageForMonitor(state->monitor.lock());
    auto  zoom       = resultShown.scale;
    layout.outputSize = (image.logicalSize() * state->monitor->m_scale * zoom).round();

    if (morph.active())
        layout.outputHotspot = morph.getHotspot() * layout.outputSize;
    else if (resultShown.press.angle > 0.002 && highres.getTexture() && highres.getBuffer()) {
        auto buf            = highres.getBuffer();
        layout.outputHotspot = Vector2D{buf->m_hotspot.x / buf->size.x, buf->m_hotspot.y / buf->size.y} * layout.outputSize;
    } else
        layout.outputHotspot = image.hotspot * state->monitor->m_scale * zoom;

    CBox   box{{}, layout.outputSize};
    Mat3x3 transform = toTransform(box, resultShown.rotation, layout.outputHotspot, resultShown.stretch.angle, resultShown.stretch.magnitude, resultShown.press.angle, resultShown.press.distance);
    const auto matrix = transform.getMatrix();

    auto transformPoint = [&](const Vector2D& point) {
        return Vector2D{matrix[0] * point.x + matrix[1] * point.y + matrix[2], matrix[3] * point.x + matrix[4] * point.y + matrix[5]};
    };

    Vector2D min = transformPoint({0, 0});
    Vector2D max = min;
    for (const auto& corner : std::array<Vector2D, 4>{{{0.0, layout.outputSize.y}, {layout.outputSize.x, 0.0}, layout.outputSize}}) {
        const auto point = transformPoint(corner);
        min.x = std::min(min.x, point.x);
        min.y = std::min(min.y, point.y);
        max.x = std::max(max.x, point.x);
        max.y = std::max(max.y, point.y);
    }

    constexpr double MARGIN = 2.0;
    const Vector2D  required{(max.x - min.x) + MARGIN * 2, (max.y - min.y) + MARGIN * 2};
    const auto      planeLimit = state->monitor->m_output->cursorPlaneSize();

    if (planeLimit == Vector2D{-1, -1}) {
        const double side = std::max({16.0, required.x, required.y});
        layout.canvasSize = {std::ceil(side), std::ceil(side)};
    } else {
        const double side = std::min(planeLimit.x, planeLimit.y);
        if (side < 16.0)
            return layout;
        layout.canvasSize = {side, side};
    }

    if (required.x > layout.canvasSize.x || required.y > layout.canvasSize.y)
        return layout;

    layout.offset       = (layout.canvasSize - (max - min)) * 0.5 - min;
    layout.planeHotspot = transformPoint(layout.outputHotspot) + layout.offset;
    layout.valid        = true;
    return layout;
}

/*
This function reimplements the hardware cursor buffer drawing.
It is largely copied from hyprland, but adjusted to allow the cursor to be rotated.
*/
SP<Aquamarine::IBuffer> CDynamicCursors::renderHardware(Pointer::CPointerManager* pointers, SP<Pointer::CPointerManager::SMonitorPointerState> state,
                                                        SP<Render::ITexture> texture) {
    if (g_pHyprRenderer->context().active())
        return nullptr;

    if (morph.active())
        texture = morph.getTexture();
    else if (resultShown.press.angle > 0.002) {
        auto high = highres.getTexture();
        if (high)
            texture = high; // load the vector cursor at high resolution for the press
    }
    if (!texture)
        return nullptr;

    const auto layout = hardwareCursorLayout(pointers, state);
    if (!layout.valid) {
        LOG(Log::TRACE, "hardware cursor does not fit the cursor plane");
        return nullptr;
    }

    auto output  = state->monitor->m_output;
    auto maxSize = layout.canvasSize;
    auto zoom    = resultShown.scale;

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

    bool finishing = false;
    Hyprutils::Utils::CScopeGuard cleanup([&] {
        if (!finishing)
            g_pHyprRenderer->abortRender();
    });

    auto& ctx         = g_pHyprRenderer->context();
    ctx.m_data.fbSize = FB->m_size;
    g_pHyprRenderer->setProjectionType(ctx, Render::RPT_FB);
    ctx.m_data.transformDamage = true;
    g_pHyprRenderer->startRenderPass(ctx);

    if (CONFIG(hwDebug))
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{CHyprColor{rand() / float(RAND_MAX), rand() / float(RAND_MAX), rand() / float(RAND_MAX), 1.F}});
    else
        g_pHyprRenderer->draw(ctx, CClearPassElement::SClearData{{0.F, 0.F, 0.F, 0.F}});

    CBox   xbox      = {layout.offset, layout.outputSize};
    // hotspot is relative to the cursor image's own origin; xbox.pos() already
    // accounts for the canvas offset (adding it here would move the hinge away
    // from the click point)
    Mat3x3 transform = toTransform(xbox, resultShown.rotation, layout.outputHotspot, resultShown.stretch.angle, resultShown.stretch.magnitude, resultShown.press.angle,
                                    resultShown.press.distance);

    drawCursor(ctx, transform, texture, xbox, damageRegion, zoom > 1 && CONFIG(highresNearest));

    finishing = true;
    g_pHyprRenderer->endRender();

    if (morph.active() && !morphHardwareLogged) {
        LOG(Log::INFO, "[dynamic-cursors] rendering morph frames on the hardware cursor plane");
        morphHardwareLogged = true;
    }

    return buf;
}

/*
Implements the hardware cursor setting.
It is also mostly the same as stock hyprland, but with the hotspot translated more into the middle.
*/
bool CDynamicCursors::setHardware(Pointer::CPointerManager* pointers, SP<Pointer::CPointerManager::SMonitorPointerState> state, SP<Aquamarine::IBuffer> buf) {
    if (!(state->monitor->m_output->getBackend()->capabilities() & Aquamarine::IBackendImplementation::eBackendCapabilities::AQ_BACKEND_CAPABILITY_POINTER))
        return false;

    if (!buf) {
        const auto cleared = state->monitor->m_output->setCursor(nullptr, {});
        if (cleared)
            state->cursorFrontBuffer = nullptr;
        return cleared;
    }

    if (!state->monitor->m_cursorSwapchain)
        return false;

    const auto layout = hardwareCursorLayout(pointers, state);
    if (!layout.valid)
        return false;

    const auto HOTSPOT = CBox{layout.planeHotspot, {0, 0}}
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
    if (Pointer::mgr()) {
        Pointer::mgr()->updateCursorBackend();
        Pointer::mgr()->damageIfSoftware();
    }
}

void CDynamicCursors::onTick(Pointer::CPointerManager* pointers) {
    morph.onTick(pointers, resultShown.scale);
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

    if (type == TICK)
        pressTilt.update();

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

    // the press dip is independent of the selected movement mode
    const double pressValue   = CONFIG(pressEnabled) ? pressTilt.value() : 0.0;
    resultMode.press.angle    = pressValue * (CONFIG(pressAngle) * (std::numbers::pi / 180.0));
    resultMode.press.distance = CONFIG(pressDistance);

    auto result = resultMode;
    result.scale *= resultShake;

    if (resultShown.hasDifference(&result, CONFIG(threshold) * (std::numbers::pi / 180.0), 0.01, 0.01, 0.002)) {
        resultShown = result;
        resultShown.clamp(CONFIG(threshold) * (std::numbers::pi / 180.0), 0.01, 0.01, 0.002); // clamp low values so it is rendered pixel-perfectly when no effect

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
        Pointer::mgr()->updateCursorBackend();

        bool entered = false;

        for (auto& m : State::monitorState()->monitors()) {
            auto state = Pointer::mgr()->stateFor(m);
            // During startup the pointer manager may not have a state for a
            // monitor that already exists in monitor state.
            if (!state)
                continue;

            if (state->entered)
                entered = true;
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

void CDynamicCursors::onButton(IPointer::SButtonEvent event) {
    if (!CONFIG(pressEnabled) || event.button != (uint32_t)CONFIG(pressButton))
        return;

    if (event.state == WL_POINTER_BUTTON_STATE_PRESSED)
        pressTilt.press();
    else
        pressTilt.release();

    // the tick notices the changed spring value and damages/updates the cursor,
    // exactly like the movement modes do. Calling updateCursorBackend() from
    // inside the input handler would be reentrant.
}

void CDynamicCursors::dispatchMagnify(std::optional<int> duration, std::optional<float> size) {
    if (!CONFIG(shakeEnabled))
        return;

    shake.force(duration, size);
}
