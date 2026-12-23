// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Settings-overlay (gear popup) headless UI tests. Drive
// om::ui::DrawSettingsOverlay / om::ui::OmUiFrame through real ImGui frames
// (NewFrame -> draw -> Render, no GPU/window) and assert the popup contract
// against a null data source.
//
// Coverage (issue #14 settings menu + the popup-ID-seeding regression):
//  - the open/close mirror (*p_open <-> BeginPopupModal result) tracks the
//    popup stack: a closed overlay mirrors false and creates no popup window,
//    even when the caller passed a stale true;
//  - the accent preset table is complete, labeled, opaque and wraps in both
//    directions, and ApplyTheme routes the chosen accent to the pure-accent
//    chrome colors the popup shows (check mark / slider grab / text link /
//    active scrollbar grab);
//  - an open->close transition empties the popup stack and the mirror flips
//    false (driven via ClosePopupToLevel -- the button's CloseCurrentPopup
//    requires the popup's own scope; the button rect is not headlessly
//    readable, see the close test-case comment);
//  - end-to-end (the core regression): a single mouse click on the gear --
//    computed from the LIVE window geometry, not a hard-coded pixel -- opens
//    the overlay. Before the fix DrawSettingsOverlay ran AFTER ImGui::End() of
//    the main window, so its BeginPopupModal seeded the popup ID from ImGui's
//    implicit fallback window while the gear's OpenPopup seeded it from
//    "OpenMonitor##main"; the IDs never matched and the popup silently never
//    opened. See the comment in ui/ui.cpp (OmUiFrame).

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_UI_SETTINGS_TESTS 1
#endif
#endif

#ifdef OM_UI_SETTINGS_TESTS

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext::Windows / LastItemData / FindWindowByName
#include "implot.h"

#include "ui/data_source.h"
#include "ui/settings_overlay.h"
#include "ui/tabs/tab_shell.h"
#include "ui/theme.h"
#include "ui/ui.h"

namespace {

// ---------------------------------------------------------------------------
// Headless ImGui + ImPlot context with the app theme and font, mirroring
// OmUiInit minus the window system (pattern shared with test_tab_cpu.cpp).
// The settings overlay does NOT need an icon font -- the gear's InvisibleButton
// and its IsItemClicked() handling run regardless of whether the glyph is drawn
// -- so the end-to-end test leaves ctx.icon_font null and still clicks it.
// OmUiInit is intentionally never called, so FontScaleDpi/FontScaleMain stay
// 1.0 and the gear geometry below is exact.
// ---------------------------------------------------------------------------
class HeadlessUi {
public:
    explicit HeadlessUi(float width, float height) {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(width, height);
        io.IniFilename = nullptr; // never write imgui.ini from tests
        io.LogFilename = nullptr;
        const om::ui::ThemeColors colors = om::ui::DarkTheme();
        om::ui::ApplyTheme(ImGui::GetStyle(), colors);
        om::ui::LoadUiFont(*io.Fonts, om::ui::kBaseFontSize); // embedded fallback
        io.Fonts->Build();
        ImPlot::CreateContext();
        om::ui::ApplyImPlotTheme(ImPlot::GetStyle(), colors);
    }
    ~HeadlessUi() {
        ImPlot::DestroyContext();
        ImGui::DestroyContext();
    }
    HeadlessUi(const HeadlessUi&) = delete;
    HeadlessUi& operator=(const HeadlessUi&) = delete;
};

// Draw-data sanity: every draw command must address vertices/indices within
// its list's buffers.
void ValidateDrawData() {
    const ImDrawData* dd = ImGui::GetDrawData();
    REQUIRE(dd != nullptr);
    std::size_t total_verts = 0;
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        total_verts += static_cast<std::size_t>(list->VtxBuffer.Size);
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (list->IdxBuffer.Size > 0) {
                REQUIRE(static_cast<std::size_t>(cmd.IdxOffset) +
                            static_cast<std::size_t>(cmd.ElemCount) <=
                        static_cast<std::size_t>(list->IdxBuffer.Size));
                for (std::size_t k = 0; k < static_cast<std::size_t>(cmd.ElemCount); ++k) {
                    const ImDrawIdx idx =
                        list->IdxBuffer[static_cast<std::size_t>(cmd.IdxOffset) + k];
                    REQUIRE(static_cast<std::size_t>(idx) <
                            static_cast<std::size_t>(list->VtxBuffer.Size));
                }
            } else {
                REQUIRE(static_cast<std::size_t>(cmd.VtxOffset) +
                            static_cast<std::size_t>(cmd.ElemCount) <=
                        static_cast<std::size_t>(list->VtxBuffer.Size));
            }
        }
    }
    CHECK(total_verts > 0);
}

std::size_t CountNonFiniteVertices() {
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd == nullptr) return 0;
    std::size_t bad = 0;
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        for (int v = 0; v < list->VtxBuffer.Size; ++v) {
            const ImVec2& p = list->VtxBuffer[static_cast<std::size_t>(v)].pos;
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) ++bad;
        }
    }
    return bad;
}

// Number of windows whose name carries the settings-overlay popup label.
// BeginPopupModal("om_settings_overlay") names its window exactly that. NOTE:
// window OBJECTS persist in ctx.Windows once created, so this count only
// distinguishes "never opened" (0) from "opened at least once" (>=1); use
// OpenPopupDepth() / the mirror for the live open/closed state.
int CountPopupWindows() {
    ImGuiContext& ctx = *ImGui::GetCurrentContext();
    int n = 0;
    for (int i = 0; i < ctx.Windows.Size; ++i) {
        const ImGuiWindow* w = ctx.Windows[static_cast<std::size_t>(i)];
        if (w->Name != nullptr && std::strstr(w->Name, "om_settings_overlay") != nullptr) ++n;
    }
    return n;
}

// Open-popup stack depth: the source of truth for "is a popup open right now".
// CloseCurrentPopup trims it back to zero; IsPopupOpen reads exactly this.
int OpenPopupDepth() { return ImGui::GetCurrentContext()->OpenPopupStack.Size; }

} // namespace

TEST_SUITE("settings overlay (headless)") {

TEST_CASE("gate: a closed overlay mirrors false and creates no popup window") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::ui::UiSettings settings;
    om::ui::ThemeColors colors = om::ui::DarkTheme();

    // A stale caller-side true must be overwritten: BeginPopupModal returns
    // false while the popup is closed and the mirror is written back, without
    // ever Begun the popup window.
    bool open = true;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("gate_probe", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    om::ui::DrawSettingsOverlay(&open, settings, colors);
    ImGui::End();
    ImGui::Render();

    CHECK_FALSE(open);               // mirror follows BeginPopupModal's false
    CHECK(OpenPopupDepth() == 0);    // nothing was ever pushed
    CHECK(CountPopupWindows() == 0); // Begin never ran -> no popup window exists
    CHECK(CountNonFiniteVertices() == 0);
}

TEST_CASE("accents: the preset table is complete, labeled, opaque and wraps") {
    const int n = om::ui::AccentPresetCount();
    CHECK(n == 5);
    const om::ui::AccentPreset* presets = om::ui::AccentPresets();
    REQUIRE(presets != nullptr);

    for (int i = 0; i < n; ++i) {
        CHECK(std::strlen(presets[i].name) > 0);    // every preset is labeled
        CHECK(presets[i].color.w == 1.0f);          // fully opaque
        const ImVec4 got = om::ui::AccentForIndex(i); // in-range agrees with the table
        CHECK(got.x == presets[i].color.x);
        CHECK(got.y == presets[i].color.y);
        CHECK(got.z == presets[i].color.z);
        CHECK(got.w == presets[i].color.w);
    }

    // Wrap-around in both directions (the combo can request any index).
    CHECK(om::ui::AccentForIndex(n).x == om::ui::AccentForIndex(0).x);         // +wrap
    CHECK(om::ui::AccentForIndex(-1).x == om::ui::AccentForIndex(n - 1).x);    // -wrap
    CHECK(om::ui::AccentForIndex(2 * n + 3).x == om::ui::AccentForIndex(3).x); // multi-wrap
    CHECK(om::ui::AccentForIndex(-(n + 2)).x == om::ui::AccentForIndex(3).x);  // negative multi-wrap
}

TEST_CASE("accents: ApplyTheme routes the accent to the popup's chrome colors") {
    for (int i = 0; i < om::ui::AccentPresetCount(); ++i) {
        CAPTURE(i);
        om::ui::ThemeColors colors = om::ui::DarkTheme();
        colors.accent = om::ui::AccentForIndex(i);
        // ApplyTheme needs no live ImGui context; a default-constructed style is
        // overwritten for every token it owns.
        ImGuiStyle style;
        om::ui::ApplyTheme(style, colors);
        // Pure-accent surfaces the settings popup shows (theme.cpp): check
        // mark, slider grab, text link, active scrollbar grab. Alpha-blended
        // tokens (CheckboxSelectedBg, ButtonActive, ...) are intentionally not
        // asserted -- they are lighten/alpha mixes, not exact accent values.
        CHECK(style.Colors[ImGuiCol_CheckMark].x == colors.accent.x);
        CHECK(style.Colors[ImGuiCol_CheckMark].y == colors.accent.y);
        CHECK(style.Colors[ImGuiCol_CheckMark].z == colors.accent.z);
        CHECK(style.Colors[ImGuiCol_SliderGrab].x == colors.accent.x);
        CHECK(style.Colors[ImGuiCol_TextLink].x == colors.accent.x);
        CHECK(style.Colors[ImGuiCol_ScrollbarGrabActive].x == colors.accent.x);
    }
}

TEST_CASE("close: an open->close transition empties the stack and the mirror flips") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::ui::UiSettings settings;
    om::ui::ThemeColors colors = om::ui::DarkTheme();
    bool open = false;

    // Frame 1: open the popup directly (no gear) and render the overlay.
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("close_probe", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::OpenPopup("om_settings_overlay");
    om::ui::DrawSettingsOverlay(&open, settings, colors);
    ImGui::End();
    ImGui::Render();
    REQUIRE(open);                     // BeginPopupModal opened it this frame
    CHECK(OpenPopupDepth() == 1);
    CHECK(CountPopupWindows() == 1);

    // Frame 2: drive the close through the popup stack. The in-popup
    // "Close" button calls CloseCurrentPopup() (settings_overlay.cpp:101),
    // which only acts inside the popup's own Begin/End scope -- from the
    // test it would be a no-op. ClosePopupToLevel(0, true) trims the same
    // OpenPopupStack the button relies on; the button's rect itself is not
    // headlessly readable (g.LastItemData is window-scoped via a parent
    // backup/restore). The gear test covers the open path end-to-end.
    ImGui::NewFrame();
    ImGui::Begin("close_probe", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::ClosePopupToLevel(0, true);
    om::ui::DrawSettingsOverlay(&open, settings, colors);
    ImGui::End();
    ImGui::Render();

    CHECK_FALSE(open);               // mirror follows the closed popup
    CHECK(OpenPopupDepth() == 0);    // stack emptied by CloseCurrentPopup
    CHECK(CountPopupWindows() >= 1); // window object persists; state is the stack
    CHECK(CountNonFiniteVertices() == 0);
}

TEST_CASE("gear: a single click on the gear opens the overlay (issue #14 fix)") {
    HeadlessUi ui{1080.0f, 1920.0f};
    om::ui::UiContext ctx;
    ctx.colors = om::ui::DarkTheme();
    ctx.colors.accent = om::ui::AccentForIndex(ctx.settings.accent_index);
    ctx.tabs.active = om::ui::Tab::COUNT; // DrawTabContent adds no items (null-safe)
    ctx.tabs.settings_open = false;
    ctx.data.reset();      // null data source -> OmUiFrame skips Update()
    ctx.simulated = false; // no SIMULATED badge
    ctx.ui_scale = 1.0f;
    ctx.icon_font = nullptr; // gear stays clickable without its glyph
    ctx.bottom_inset_px = 0.0f;

    // Setup frame: neutral mouse so nothing is hovered/active; builds the main
    // window geometry we then read to place the click. NewFrame resolves hover
    // against the PREVIOUS frame's window layout, so this frame must exist
    // before the click frame.
    ImGui::GetIO().MousePos = ImVec2(-1.0f, -1.0f);
    ImGui::GetIO().MouseDown[0] = false;
    ImGui::NewFrame();
    om::ui::OmUiFrame(ctx, 1.0f / 60.0f);
    ImGui::Render();
    ValidateDrawData();

    CHECK_FALSE(ctx.tabs.settings_open);
    CHECK(CountPopupWindows() == 0); // never opened -> no popup window at all

    // Gear geometry, read from the live window (not hard-coded): DrawTabBar
    // pins the gear to (window right edge - WindowPadding.x - bar_h, row_y).
    ImGuiWindow* win = ImGui::FindWindowByName("OpenMonitor##main");
    REQUIRE(win != nullptr);
    const ImVec2 wpad = ImGui::GetStyle().WindowPadding; // base (10, 8) after the frame's push/pop
    const float bar_h = ImGui::GetFrameHeight() * 1.6f;
    const float row_y = win->Pos.y + wpad.y + ctx.bottom_inset_px;
    const float right_edge = win->Pos.x + win->Size.x - wpad.x;
    const ImVec2 gear_center(right_edge - bar_h * 0.5f, row_y + bar_h * 0.5f);

    // Click frame: a single press over the gear. IsItemClicked is press-based,
    // so the gear fires on this one frame and OpenPopup seeds the popup ID from
    // "OpenMonitor##main"; DrawSettingsOverlay (inside Begin/End) seeds the same
    // ID, so BeginPopupModal sees it open in the SAME frame.
    ImGui::GetIO().MousePos = gear_center;
    ImGui::GetIO().MouseDown[0] = true;
    ImGui::NewFrame();
    om::ui::OmUiFrame(ctx, 1.0f / 60.0f);
    ImGui::Render();
    ValidateDrawData();

    REQUIRE(ctx.tabs.settings_open); // THE regression assertion: popup opened
    CHECK(CountPopupWindows() == 1);
    CHECK(OpenPopupDepth() == 1);
    CHECK(CountNonFiniteVertices() == 0);

    // Release + idle frames: the modal popup must stay open (no spurious close)
    // even though the mouse rests outside it.
    ImGui::GetIO().MouseDown[0] = false;
    for (int f = 0; f < 3; ++f) {
        ImGui::NewFrame();
        om::ui::OmUiFrame(ctx, 1.0f / 60.0f);
        ImGui::Render();
        CHECK(ctx.tabs.settings_open);
        CHECK(CountPopupWindows() == 1);
    }
    CHECK(OpenPopupDepth() == 1);
}

TEST_CASE("mem unit: GiB is the default and the overlay renders the toggle") {
    // State defaults: the settings struct, the utility's default and the
    // process-wide bridge all start at GiB (the toggle's required default).
    // Reset the bridge first so test order never leaks state.
    om::ui::memfmt::SetActiveUnit(om::ui::memfmt::kDefaultUnit);
    om::ui::UiSettings settings;
    CHECK(settings.mem_unit == om::ui::memfmt::Unit::Gib);
    CHECK(om::ui::memfmt::kDefaultUnit == om::ui::memfmt::Unit::Gib);
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gib);

    // Render the overlay with the popup open: the new "Memory units" combo
    // must render without faults (the combo item rects are not headlessly
    // readable, so the state transition below is driven through the exposed
    // sync function instead of a synthetic click).
    HeadlessUi ui{1080.0f, 1920.0f};
    om::ui::ThemeColors colors = om::ui::DarkTheme();
    bool open = false;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("mem_unit_probe", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::OpenPopup("om_settings_overlay");
    om::ui::DrawSettingsOverlay(&open, settings, colors);
    ImGui::End();
    ImGui::Render();
    CHECK(open);
    CHECK(OpenPopupDepth() == 1);
    CHECK(CountNonFiniteVertices() == 0);
    ValidateDrawData();

    // Toggle state: flipping the setting and syncing the bridge is exactly
    // what the combo's Selectable handler does; the MEM tab reads the bridge.
    settings.mem_unit = om::ui::memfmt::Unit::Gb;
    om::ui::SyncActiveMemUnit(settings);
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gb);
    CHECK(om::ui::memfmt::FormatMib(4800.0f, om::ui::memfmt::ActiveUnit()) == "5.03 GB");
    settings.mem_unit = om::ui::memfmt::Unit::Gib;
    om::ui::SyncActiveMemUnit(settings);
    CHECK(om::ui::memfmt::ActiveUnit() == om::ui::memfmt::Unit::Gib);
    CHECK(om::ui::memfmt::FormatMib(4800.0f, om::ui::memfmt::ActiveUnit()) == "4.69 GiB");
}

} // TEST_SUITE

#endif // OM_UI_SETTINGS_TESTS
