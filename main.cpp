// hyprtileresize — resize tiled windows by dragging their shared border.
// Copyright (C) 2026 Nagon-SV
// SPDX-License-Identifier: GPL-3.0-only
//
// The built-in general:resize_on_border does not work for tiled windows without
// gaps (gaps_in = 0): on a shared border the pointer is always inside one of the
// windows, and Hyprland's hit-testing never treats that border as a separate
// grab area. This plugin finds shared borders between tiled targets on the
// active workspace and, on a plain LMB press (within
// ±plugin:hyprtileresize:grab_area of the border), starts Hyprland's regular
// drag-resize (LayoutManager::beginDragTarget). The active layout algorithm
// (master, dwindle, etc.) then updates the sizes, so no gaps or borders are
// needed.

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/SharedDefs.hpp>
#include <hyprland/src/config/values/types/BoolValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/desktop/state/ViewQuery.hpp>
#include <hyprland/src/desktop/state/ViewState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/space/Space.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/pointer/cursor/CursorShapeOverrideController.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

static HANDLE g_handle = nullptr;

static SP<Config::Values::CIntValue>  g_grabArea;
static SP<Config::Values::CBoolValue> g_hoverCursor;

static CHyprSignalListener g_mouseMoveListener;
static CHyprSignalListener g_mouseButtonListener;
static CHyprSignalListener g_dragEndedListener;
static CHyprSignalListener g_pointerFocusListener;

// The button whose press we captured for resizing (0 — none captured). It stays
// captured until release even if Hyprland finishes the drag earlier (e.g. on a
// key press).
static uint32_t g_capturedButton   = 0;
static bool     g_cursorOverridden = false;

// Tolerance when comparing borders of adjacent targets (pixels).
static constexpr double EDGE_EPS = 1.5;

struct SResizeHit {
    SP<Layout::ITarget> target;
    Layout::eRectCorner corner = Layout::CORNER_NONE;
    std::string         cursor;
};

static bool hasActiveModifier() {
    // Caps Lock and other "sticky" masks are ignored: only real modifiers matter.
    const auto ACTIVE_MODS = Input::HL_MODIFIER_SHIFT | Input::HL_MODIFIER_CTRL | Input::HL_MODIFIER_ALT | Input::HL_MODIFIER_META;
    return static_cast<bool>(g_pInputManager->getModsFromAllKBs() & ACTIVE_MODS);
}

static bool isUsableTiledTarget(const SP<Layout::ITarget>& target) {
    if (!target || target->floating())
        return false;

    const auto WINDOW = target->window();
    return WINDOW && WINDOW->mapped() && !WINDOW->isHidden();
}

// The pointer must be over a tiled window, not over a layer surface (panel,
// bar, menu), a floating window or a popup.
static bool pointerIsOverTiledWindow(const Vector2D& pos, const IPointer::SButtonEvent* event) {
    const auto SURFACE = g_pSeatManager->m_state.pointerFocus.lock();
    if (!SURFACE)
        return false;

    const auto WINDOW = Desktop::viewState()->query().type(Desktop::View::VIEW_TYPE_WINDOW).surface(SURFACE).runWindow();
    if (!WINDOW || !WINDOW->mapped() || WINDOW->isHidden() || WINDOW->isFloating())
        return false;

    if (WINDOW->hasPopupAt(pos))
        return false;

    if (event && WINDOW->presentation().checkInputOnDecorations(INPUT_TYPE_BUTTON, pos, *event))
        return false;

    return true;
}

static std::optional<SResizeHit> findResizeHit(const Vector2D& pos) {
    if (!g_pInputManager || !g_layoutManager || !g_grabArea)
        return std::nullopt;

    const int GRAB = std::clamp<int>(g_grabArea->value(), 1, 40);

    const auto MONITOR = State::monitorState()->query().vec(pos).run();
    if (!MONITOR)
        return std::nullopt;

    const auto WORKSPACE = MONITOR->m_activeSpecialWorkspace ? MONITOR->m_activeSpecialWorkspace : MONITOR->m_activeWorkspace;
    if (!WORKSPACE)
        return std::nullopt;

    const auto SPACE = WORKSPACE->space();
    if (!SPACE)
        return std::nullopt;

    if (Fullscreen::controller()->hasFullscreen(WORKSPACE, true))
        return std::nullopt;

    struct SEntry {
        SP<Layout::ITarget> target;
        CBox                box;
    };

    std::vector<SEntry> entries;
    for (const auto& WEAK : SPACE->targets()) {
        const auto TARGET = WEAK.lock();
        if (!isUsableTiledTarget(TARGET))
            continue;

        entries.push_back({TARGET, TARGET->position()});
    }

    std::optional<SResizeHit> best;
    double                    bestScore = 1e9;

    // Of two adjacent targets pick the one that is not in pseudo mode: otherwise
    // the stock resizeTarget would only change the pseudo size, not the layout.
    auto pickTarget = [](const SP<Layout::ITarget>& primary, Layout::eRectCorner primaryCorner, const SP<Layout::ITarget>& secondary, Layout::eRectCorner secondaryCorner) {
        if (primary && !primary->isPseudo())
            return std::pair{primary, primaryCorner};
        if (secondary && !secondary->isPseudo())
            return std::pair{secondary, secondaryCorner};
        return std::pair{primary, primaryCorner};
    };

    auto consider = [&](const SP<Layout::ITarget>& target, Layout::eRectCorner corner, const std::string& cursor, double distance, bool horizontal) {
        if (distance > GRAB)
            return;

        // On an exact T-junction hit slightly prefer the vertical border.
        const double SCORE = distance + (horizontal ? 0.001 : 0.0);
        if (SCORE >= bestScore)
            return;

        bestScore = SCORE;
        best      = SResizeHit{target, corner, cursor};
    };

    for (size_t i = 0; i < entries.size(); ++i) {
        for (size_t j = i + 1; j < entries.size(); ++j) {
            const auto& A = entries[i];
            const auto& B = entries[j];

            // Vertical shared border: A is left of B or B is left of A.
            auto checkVertical = [&](const SEntry& LEFT, const SEntry& RIGHT) {
                const double LEFT_EDGE  = LEFT.box.x + LEFT.box.width;
                const double RIGHT_EDGE = RIGHT.box.x;
                if (std::abs(LEFT_EDGE - RIGHT_EDGE) > EDGE_EPS)
                    return;

                const double TOP    = std::max(LEFT.box.y, RIGHT.box.y);
                const double BOTTOM = std::min(LEFT.box.y + LEFT.box.height, RIGHT.box.y + RIGHT.box.height);
                if (BOTTOM - TOP <= 1.0)
                    return;

                if (pos.y < TOP || pos.y > BOTTOM)
                    return;

                const double BOUNDARY = (LEFT_EDGE + RIGHT_EDGE) / 2.0;
                const double DIST     = std::abs(pos.x - BOUNDARY);
                const auto [TARGET, CORNER] = pickTarget(LEFT.target, Layout::CORNER_RIGHT, RIGHT.target, Layout::CORNER_LEFT);
                consider(TARGET, CORNER, "ew-resize", DIST, false);
            };

            if (A.box.x <= B.box.x) {
                checkVertical(A, B);
            } else {
                checkVertical(B, A);
            }

            // Horizontal shared border: A is above B or B is above A.
            auto checkHorizontal = [&](const SEntry& TOP, const SEntry& BOTTOM_BOX) {
                const double TOP_EDGE    = TOP.box.y + TOP.box.height;
                const double BOTTOM_EDGE = BOTTOM_BOX.box.y;
                if (std::abs(TOP_EDGE - BOTTOM_EDGE) > EDGE_EPS)
                    return;

                const double LEFT  = std::max(TOP.box.x, BOTTOM_BOX.box.x);
                const double RIGHT = std::min(TOP.box.x + TOP.box.width, BOTTOM_BOX.box.x + BOTTOM_BOX.box.width);
                if (RIGHT - LEFT <= 1.0)
                    return;

                if (pos.x < LEFT || pos.x > RIGHT)
                    return;

                const double BOUNDARY = (TOP_EDGE + BOTTOM_EDGE) / 2.0;
                const double DIST     = std::abs(pos.y - BOUNDARY);
                const auto [TARGET, CORNER] = pickTarget(TOP.target, Layout::CORNER_BOTTOM, BOTTOM_BOX.target, Layout::CORNER_TOP);
                consider(TARGET, CORNER, "ns-resize", DIST, true);
            };

            if (A.box.y <= B.box.y) {
                checkHorizontal(A, B);
            } else {
                checkHorizontal(B, A);
            }
        }
    }

    return best;
}

static bool dragActive() {
    return g_layoutManager && g_layoutManager->dragController() && g_layoutManager->dragController()->target();
}

static void refreshHover() {
    if (!g_pInputManager || !Pointer::Cursor::overrideController)
        return;

    if (g_capturedButton != 0 || dragActive())
        return;

    const auto POS = g_pInputManager->getMouseCoordsInternal();

    std::optional<SResizeHit> hit;
    if (g_hoverCursor && g_hoverCursor->value() && !hasActiveModifier() && pointerIsOverTiledWindow(POS, nullptr))
        hit = findResizeHit(POS);

    if (hit) {
        Pointer::Cursor::overrideController->setOverride(hit->cursor, Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
        g_cursorOverridden = true;
    } else if (g_cursorOverridden) {
        Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
        g_cursorOverridden = false;
    }
}

static void onDragEnded() {
    // The DragController draws the cursor during a drag; once it ends, restore
    // the border highlight if the pointer is still over a border.
    refreshHover();
}

static void onMouseMove(const Vector2D& pos, Event::SCallbackInfo& info) {
    // The event fires before InputManager updates pointerFocus, so the cursor is
    // also recalculated in the pointerFocusChange handler.
    refreshHover();
}

static void onMouseButton(const IPointer::SButtonEvent& event, Event::SCallbackInfo& info) {
    if (!g_layoutManager || !g_pInputManager)
        return;

    constexpr uint32_t LEFT_BUTTON = 272;

    if (g_capturedButton != 0) {
        // While our button is held, keep other buttons away from KeybindManager:
        // it calls endDragTarget() on any mouse event and would break the drag.
        info.cancelled = true;

        if (event.button == g_capturedButton && event.state == WL_POINTER_BUTTON_STATE_RELEASED) {
            // Hyprland will not finish our drag on its own: no mouse bind was
            // pressed and we take the event before KeybindManager, so call
            // endDragTarget here.
            g_capturedButton = 0;
            if (dragActive())
                g_layoutManager->endDragTarget();
            refreshHover();
        }
        return;
    }

    if (event.button != LEFT_BUTTON || event.state != WL_POINTER_BUTTON_STATE_PRESSED)
        return;

    // Do not intercept if another drag is already active (e.g. SUPER+LMB/RMB)
    // or a modifier is held (SUPER+LMB, SUPER+SHIFT+RMB, etc.).
    if (dragActive() || hasActiveModifier())
        return;

    if (g_pSessionLockManager && g_pSessionLockManager->isSessionLocked())
        return;

    const auto POS = g_pInputManager->getMouseCoordsInternal();

    if (!pointerIsOverTiledWindow(POS, &event))
        return;

    const auto HIT = findResizeHit(POS);
    if (!HIT || !HIT->target)
        return;

    g_layoutManager->beginDragTarget(HIT->target, MBIND_RESIZE, HIT->corner, true);
    if (!g_layoutManager->dragController()->target())
        return;

    g_capturedButton = event.button;
    info.cancelled   = true;
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    g_handle = handle;

    const std::string HASH        = __hyprland_api_get_hash();
    const std::string CLIENT_HASH = __hyprland_api_get_client_hash();

    if (HASH != CLIENT_HASH) {
        HyprlandAPI::addNotification(g_handle,
                                     "[hyprtileresize] Header version does not match the running Hyprland",
                                     CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
        throw std::runtime_error("[hyprtileresize] Version mismatch");
    }

    g_grabArea = Hyprutils::Memory::makeShared<Config::Values::CIntValue>(
        "plugin:hyprtileresize:grab_area", "Grab area around a shared tiled-window border on each side, px", 8,
        Config::Values::SIntValueOptions{.min = 1, .max = 40});
    g_hoverCursor = Hyprutils::Memory::makeShared<Config::Values::CBoolValue>(
        "plugin:hyprtileresize:hover_cursor", "Show a resize cursor over shared tiled-window borders", true);

    HyprlandAPI::addConfigValueV2(g_handle, g_grabArea);
    HyprlandAPI::addConfigValueV2(g_handle, g_hoverCursor);

    g_mouseMoveListener    = Event::bus()->m_events.input.mouse.move.listen(onMouseMove);
    g_mouseButtonListener  = Event::bus()->m_events.input.mouse.button.listen(onMouseButton);
    g_dragEndedListener    = g_layoutManager->dragController()->m_events.ended.listen(onDragEnded);
    g_pointerFocusListener = g_pSeatManager->m_events.pointerFocusChange.listen([] { refreshHover(); });

    return {"hyprtileresize", "Resize tiled windows by dragging their shared border without gaps", "Nagon-SV", "1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    if (g_cursorOverridden && Pointer::Cursor::overrideController) {
        Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_UNKNOWN);
        g_cursorOverridden = false;
    }

    g_mouseMoveListener.reset();
    g_mouseButtonListener.reset();
    g_dragEndedListener.reset();
    g_pointerFocusListener.reset();
    g_capturedButton = 0;
}
