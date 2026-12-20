// SPDX-License-Identifier: GPL-3.0-only
// SPDX-FileCopyrightText: 2026 OpenMonitor contributors
//
// Graph timing/motion headless tests (issue #17): prove the history-graph
// widget MOVES and UPDATES correctly under timed resource changes — draw
// data changes when samples change, the x-window slides when the ring
// advances, sentinels never reach the renderer as non-finite geometry, a
// frozen source produces byte-identical frames (no phantom motion), and
// both portrait and landscape render full-width bands.
//
// Widget contract (ui/widgets/history_graph.cpp, verified):
//  - X is the sample-index domain [0, count-1], right-aligned, forced every
//    frame with ImPlotCond_Always; the visible window is exactly the
//    available history.
//  - Fill mode: PlotShaded, spec.FillAlpha = 0.35 (fill vertex color =
//    series color with alpha x 0.35), sentinels clamped (SanitizeFillSamples:
//    non-finite/negative -> baseline 0, above range -> range max).
//  - Line mode: PlotLine with ImPlotLineFlags_SkipNaN, sentinels become NaN
//    gaps (SanitizeLineSamples; leading invalid run hold-filled).
//  - A count-N series yields N-1 line segments (N-1 quads when chained).
//
// No GPU/window needed — ImGui + ImPlot run headless (same pattern as
// tests/test_tab_net.cpp).

#include <doctest/doctest.h>

#if defined(__has_include)
#if __has_include("imgui.h") && __has_include("implot.h")
#define OM_GRAPH_TIMING_TESTS 1
#endif
#endif

#ifdef OM_GRAPH_TIMING_TESTS

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "implot.h"

#include "ui/theme.h"
#include "ui/widgets/history_graph.h"

namespace {

using om::ui::widgets::GraphSeries;

// Distinctive series color; fill/line vertex colors are derived from it.
constexpr ImVec4 kSeriesColor = ImVec4(0.30f, 0.55f, 0.95f, 1.0f);
constexpr float kFillAlpha = 0.35f; // must match DrawHistoryGraph

// ---------------------------------------------------------------------------
// Headless ImGui + ImPlot context with the app theme and font (mirrors
// OmUiInit minus the window system; same scaffold as test_tab_net.cpp).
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
        om::ui::LoadUiFont(*io.Fonts, om::ui::kBaseFontSize);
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

constexpr ImGuiWindowFlags kWindowFlags =
    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

// One full frame: NewFrame -> widget window -> DrawHistoryGraph -> Render.
void RenderGraphFrame(std::span<const GraphSeries> series) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("graph_burst_widget", nullptr, kWindowFlags);
    om::ui::widgets::DrawHistoryGraph(
        "burst_graph", series,
        om::ui::widgets::GraphConfig{.y_unit = "%",
                                     .show_legend = false,
                                     .interactive = false});
    ImGui::End();
    ImGui::Render();
}

GraphSeries MakeSeries(const std::vector<float>& samples, bool filled,
                       const char* label = "S") {
    return GraphSeries{.label = label,
                       .samples = samples.data(),
                       .count = static_cast<int>(samples.size()),
                       .color = kSeriesColor,
                       .filled = filled,
                       .line_weight = 1.5f};
}

// Deterministic in-range sample ramp (50 +/- 25 sine + slow drift).
std::vector<float> RampSamples(int n, float phase = 0.0f) {
    std::vector<float> v(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        v[static_cast<size_t>(i)] =
            50.0f + 25.0f * std::sinf(static_cast<float>(i) * 0.21f + phase) +
            0.03f * static_cast<float>(i);
    }
    return v;
}

// ---------------------------------------------------------------------------
// Draw-data extraction helpers.
// ---------------------------------------------------------------------------
struct VertexRec {
    float x;
    float y;
    std::uint32_t col;
};

// Raw byte snapshot of every draw list (vertex bits + indices). Two frames
// with identical inputs must produce identical snapshots; any change in
// rendered geometry changes the snapshot.
std::vector<std::uint32_t> TakeSnapshot() {
    std::vector<std::uint32_t> out;
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd == nullptr) return out;
    out.push_back(static_cast<std::uint32_t>(dd->CmdListsCount));
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        out.push_back(static_cast<std::uint32_t>(list->VtxBuffer.Size));
        const float* verts = reinterpret_cast<const float*>(list->VtxBuffer.Data);
        for (int v = 0; v < list->VtxBuffer.Size; ++v) {
            for (int k = 0; k < 5; ++k) { // x, y, uv.u, uv.v, col bits
                out.push_back(std::bit_cast<std::uint32_t>(verts[5 * v + k]));
            }
        }
        out.push_back(static_cast<std::uint32_t>(list->IdxBuffer.Size));
        for (const ImDrawIdx idx : list->IdxBuffer) {
            out.push_back(static_cast<std::uint32_t>(idx));
        }
    }
    return out;
}

std::vector<VertexRec> CollectVertices() {
    std::vector<VertexRec> out;
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd == nullptr) return out;
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        const float* verts = reinterpret_cast<const float*>(list->VtxBuffer.Data);
        for (int v = 0; v < list->VtxBuffer.Size; ++v) {
            out.push_back(VertexRec{verts[5 * v + 0], verts[5 * v + 1],
                                    std::bit_cast<std::uint32_t>(verts[5 * v + 4])});
        }
    }
    return out;
}

std::uint32_t SeriesLineColor() {
    return ImGui::ColorConvertFloat4ToU32(ImColor(kSeriesColor));
}

std::uint32_t SeriesFillColor() {
    return ImGui::ColorConvertFloat4ToU32(
        ImColor(kSeriesColor.x, kSeriesColor.y, kSeriesColor.z,
                kSeriesColor.w * kFillAlpha));
}

// Index-keyed y map of the line-colored vertices: pixel x -> sample index
// via the observed domain endpoints (x_min <-> index 0, x_max <-> count-1;
// the widget pins the index domain [0, count-1] across the full window).
std::map<int, float> LineValueMap(const std::vector<VertexRec>& verts,
                                  std::uint32_t line_col, int count) {
    std::map<int, float> m;
    float xmin = 1e30f, xmax = -1e30f;
    for (const VertexRec& v : verts) {
        if (v.col != line_col) continue;
        xmin = std::fminf(xmin, v.x);
        xmax = std::fmaxf(xmax, v.x);
    }
    if (count <= 1 || !(xmax > xmin)) return m; // degenerate
    for (const VertexRec& v : verts) {
        if (v.col != line_col) continue;
        const int idx = static_cast<int>(std::lround(
            (v.x - xmin) / (xmax - xmin) * static_cast<float>(count - 1)));
        m.insert_or_assign(idx, v.y);
    }
    return m;
}

int CountNonFiniteVertices() {
    int bad = 0;
    const ImDrawData* dd = ImGui::GetDrawData();
    if (dd == nullptr) return 0;
    for (int i = 0; i < dd->CmdListsCount; ++i) {
        const ImDrawList* list = dd->CmdLists[i];
        const float* verts = reinterpret_cast<const float*>(list->VtxBuffer.Data);
        for (int v = 0; v < list->VtxBuffer.Size; ++v) {
            for (int k = 0; k < 4; ++k) { // x, y, uv.u, uv.v (col is u32)
                if (!std::isfinite(verts[5 * v + k])) ++bad;
            }
        }
    }
    return bad;
}

ImGuiWindow* FindWindowByName(const char* name) {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx == nullptr) return nullptr;
    for (int i = 0; i < ctx->Windows.Size; ++i) {
        ImGuiWindow* w = ctx->Windows[i];
        const char* hash = std::strstr(w->Name, "##");
        const size_t len = hash != nullptr ? static_cast<size_t>(hash - w->Name)
                                           : std::strlen(w->Name);
        if (len == std::strlen(name) && std::strncmp(w->Name, name, len) == 0) {
            return w;
        }
    }
    return nullptr;
}

// Structural sanity: every draw command addresses vertices/indices within
// its list's buffers (same check as test_tab_net.cpp's ValidateDrawData).
void ValidateDrawDataStructure() {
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
                for (std::size_t k = 0; k < static_cast<std::size_t>(cmd.ElemCount);
                     ++k) {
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

// All vertices lie within the widget window rect (plus margin).
void CheckVerticesInWindowRect(float margin = 8.0f) {
    ImGuiWindow* w = FindWindowByName("graph_burst_widget");
    REQUIRE(w != nullptr);
    const ImRect r = w->Rect();
    for (const VertexRec& v : CollectVertices()) {
        CHECK(v.x >= r.Min.x - margin);
        CHECK(v.x <= r.Max.x + margin);
        CHECK(v.y >= r.Min.y - margin);
        CHECK(v.y <= r.Max.y + margin);
    }
}

} // namespace

TEST_SUITE("graph timing (headless)") {

TEST_CASE("motion: a changed sample changes the rendered geometry") {
    HeadlessUi ui{1080.0f, 2400.0f};
    std::vector<float> a = RampSamples(300);
    std::vector<float> b = a;
    b[299] = std::fminf(b[299] + 10.0f, 99.0f);

    std::vector<GraphSeries> sa{MakeSeries(a, false)};
    RenderGraphFrame(sa);
    ValidateDrawDataStructure();
    const std::vector<std::uint32_t> snap_a = TakeSnapshot();

    std::vector<GraphSeries> sb{MakeSeries(b, false)};
    RenderGraphFrame(sb);
    ValidateDrawDataStructure();
    const std::vector<std::uint32_t> snap_b = TakeSnapshot();

    CHECK(snap_a != snap_b); // the graph moved
    // Geometry-level confirmation: re-render both and compare value maps —
    // the changed sample (index 299) must show up at its x position.
    const std::uint32_t line_col = SeriesLineColor();
    std::map<int, float> m_b;
    {
        std::vector<GraphSeries> sb2{MakeSeries(b, false)};
        RenderGraphFrame(sb2);
        m_b = LineValueMap(CollectVertices(), line_col, 300);
    }
    std::map<int, float> m_a;
    {
        std::vector<GraphSeries> sa2{MakeSeries(a, false)};
        RenderGraphFrame(sa2);
        m_a = LineValueMap(CollectVertices(), line_col, 300);
    }
    bool differs = false;
    for (const auto& [k, y] : m_a) {
        auto it = m_b.find(k);
        if (it == m_b.end() || std::fabs(it->second - y) > 1e-3f) {
            differs = true;
            break;
        }
    }
    CHECK(differs);
}

TEST_CASE("slide: ring-full shift moves values left (oldest drops)") {
    HeadlessUi ui{1080.0f, 2400.0f};
    const std::vector<float> v0 = RampSamples(300);
    std::vector<float> v1(300);
    for (int i = 0; i < 299; ++i) v1[static_cast<size_t>(i)] = v0[static_cast<size_t>(i + 1)];
    v1[299] = 12.0f; // new sample arrives

    const std::uint32_t line_col = SeriesLineColor();
    std::map<int, float> m0;
    {
        std::vector<GraphSeries> s{MakeSeries(v0, false)};
        RenderGraphFrame(s);
        ValidateDrawDataStructure();
        m0 = LineValueMap(CollectVertices(), line_col, 300);
    }
    std::map<int, float> m1;
    {
        std::vector<GraphSeries> s{MakeSeries(v1, false)};
        RenderGraphFrame(s);
        ValidateDrawDataStructure();
        m1 = LineValueMap(CollectVertices(), line_col, 300);
    }
    REQUIRE(!m0.empty());
    REQUIRE(!m1.empty());

    // After the shift, frame2's value at index i equals frame1's value at
    // index i+1 (same x pixels: the index domain is identical). Matched
    // indices must dominate — a coincidence would not survive 250+ matches.
    int matched = 0;
    for (const auto& [i, y1] : m1) {
        auto it = m0.find(i + 1);
        if (it != m0.end() && std::fabs(it->second - y1) < 1e-2f) ++matched;
    }
    CHECK(matched > 250);

    // Index-domain density: the domain [0, count-1] always spans the window,
    // so growing the ring (150 -> 300 samples) must roughly DOUBLE the number
    // of plotted line vertices (149 -> 299 segments), not widen the span.
    auto CountLineVerts = [&line_col](const std::vector<float>& data) {
        std::vector<GraphSeries> s{MakeSeries(data, false)};
        RenderGraphFrame(s);
        int n = 0;
        for (const VertexRec& v : CollectVertices()) {
            if (v.col == line_col) ++n;
        }
        return n;
    };
    const std::vector<float> small = RampSamples(150);
    const std::vector<float> big = RampSamples(300);
    const int verts_small = CountLineVerts(small);
    const int verts_big = CountLineVerts(big);
    CHECK(verts_big > verts_small);
    CHECK(verts_big > (verts_small * 3) / 2); // ~2x: denser sampling
}

TEST_CASE("sanitation: sentinels never reach the renderer as non-finite") {
    HeadlessUi ui{1080.0f, 2400.0f};
    const std::uint32_t fill_col = SeriesFillColor();

    auto BuildPoisoned = [](std::vector<float>& out) {
        out = RampSamples(300);
        for (int i = 0; i < 300; i += 1) {
            if (i % 17 == 0) out[static_cast<size_t>(i)] = -1.0f;      // sentinel
            if (i % 23 == 5) out[static_cast<size_t>(i)] =
                std::numeric_limits<float>::quiet_NaN();               // NaN
            if (i % 29 == 7) out[static_cast<size_t>(i)] = 150.0f;     // above range
        }
    };

    // Line mode: SkipNaN drops touching segments; no NaN vertex may exist.
    std::vector<float> poisoned;
    BuildPoisoned(poisoned);
    {
        std::vector<GraphSeries> s{MakeSeries(poisoned, false)};
        RenderGraphFrame(s);
        ValidateDrawDataStructure();
        CHECK(CountNonFiniteVertices() == 0);
        CheckVerticesInWindowRect();
    }
    // Fill mode: clamped sentinels; finite, bounded, and actually drawn.
    {
        std::vector<GraphSeries> s{MakeSeries(poisoned, true)};
        RenderGraphFrame(s);
        ValidateDrawDataStructure();
        CHECK(CountNonFiniteVertices() == 0);
        CheckVerticesInWindowRect();
        int fill_verts = 0;
        for (const VertexRec& v : CollectVertices()) {
            if (v.col == fill_col) ++fill_verts;
        }
        CHECK(fill_verts > 0);
    }
    // All-invalid series: renders nothing harmful, never crashes.
    std::vector<float> all_bad(300, -1.0f);
    {
        std::vector<GraphSeries> s{MakeSeries(all_bad, false)};
        RenderGraphFrame(s); // must not crash
        CHECK(CountNonFiniteVertices() == 0);
    }
    {
        std::vector<GraphSeries> s{MakeSeries(all_bad, true)};
        RenderGraphFrame(s); // must not crash
        CHECK(CountNonFiniteVertices() == 0);
    }
}

TEST_CASE("frozen: identical data renders byte-identical frames") {
    HeadlessUi ui{1080.0f, 2400.0f};
    std::vector<float> fixed = RampSamples(300);
    std::vector<GraphSeries> s{MakeSeries(fixed, true)};

    RenderGraphFrame(s);
    const std::vector<std::uint32_t> snap1 = TakeSnapshot();
    RenderGraphFrame(s); // same data, next frame
    const std::vector<std::uint32_t> snap2 = TakeSnapshot();

    REQUIRE(!snap1.empty());
    CHECK(snap1 == snap2); // no phantom motion on a frozen source
}

TEST_CASE("orientation: portrait and landscape render full-width bands") {
    struct Orientation { float w; float h; };
    const Orientation orientations[] = {{1080.0f, 2400.0f}, {2400.0f, 1080.0f}};

    for (const Orientation& o : orientations) {
        HeadlessUi ui{o.w, o.h};
        std::vector<float> samples = RampSamples(300);
        std::vector<GraphSeries> s{MakeSeries(samples, true)};
        RenderGraphFrame(s);
        ValidateDrawDataStructure();
        CHECK(CountNonFiniteVertices() == 0);
        CHECK(FindWindowByName("graph_burst_widget") != nullptr);
        // NOTE: ImPlot::BeginPlot renders inside the CURRENT window (no
        // separate plot window exists) — the plot's presence is proven by
        // its vertices below.

        const std::uint32_t fill_col = SeriesFillColor();
        int fill_verts = 0;
        float xmin = 1e30f, xmax = -1e30f;
        for (const VertexRec& v : CollectVertices()) {
            if (v.col != fill_col) continue;
            ++fill_verts;
            xmin = std::fminf(xmin, v.x);
            xmax = std::fmaxf(xmax, v.x);
        }
        CHECK(fill_verts > 0);
        // The index domain spans the window: the band must cover most of it.
        CHECK(xmax - xmin > 0.5f * o.w);
        CheckVerticesInWindowRect();
    }
}

} // TEST_SUITE("graph timing (headless)")

#endif // OM_GRAPH_TIMING_TESTS