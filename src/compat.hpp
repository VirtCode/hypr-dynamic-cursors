#pragma once

// Hyprland 0.58+ moved several cursor/event-loop APIs. Keep the plugin
// buildable against both current Hyprland and the 0.57.x headers.
#if __has_include(<hyprland/src/pointer/cursor/CursorVisibilityController.hpp>)
#define DC_HYPRLAND_NEW_API 1
#define DC_EVENT_LOOP_TIMER EventLoop::CEventLoopTimer
#define DC_EVENT_LOOP_MGR EventLoop::mgr()
#define DC_RENDERER Render::renderer()
#define DC_COMPOSITOR Core::compositor()
#define DC_MOST_HZ_MONITOR State::monitorState()->mostHzMonitor()
#else
#define DC_HYPRLAND_NEW_API 0
#define DC_EVENT_LOOP_TIMER CEventLoopTimer
#define DC_EVENT_LOOP_MGR g_pEventLoopManager
#define DC_RENDERER g_pHyprRenderer
#define DC_COMPOSITOR g_pCompositor
#define DC_MOST_HZ_MONITOR (g_pHyprRenderer ? g_pHyprRenderer->m_mostHzMonitor : nullptr)
#endif
