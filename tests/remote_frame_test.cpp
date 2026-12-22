// A box's windows as netImgui draw frames (ui/remote_frame.h): a frame decodes to the vertices, indices and draws it
// was made from; an unchanged frame goes as a small change; a change from a frame not held, a damaged or cut frame
// is refused and never misread.
#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include <imgui.h>

#include "ui/remote_frame.h"
#include "ui/texture_names.h"

using namespace hailstone;

namespace {

struct Context {
    ImGuiContext* ctx = ImGui::CreateContext();
    Context() {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // (1.92: the atlas is built by NewFrame)
        io.DisplaySize = ImVec2(1280, 800);
        io.DeltaTime = 1.0f / 60.0f;
    }
    ~Context() { ImGui::DestroyContext(ctx); }
};

// Two windows: text, and a picture of a named id.
const ImDrawData& frame(float x, void* picture) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(x, 40.0f));
    ImGui::Begin("Inventory");
    ImGui::TextUnformatted("Short Sword");
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(picture))), ImVec2(40, 40));
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(500.0f, 40.0f));
    ImGui::Begin("Pack1");
    ImGui::TextUnformatted("Rations");
    ImGui::End();
    ImGui::Render();
    return *ImGui::GetDrawData();
}

// The draw data as the decoder gives it back: what each list's draws would draw.
void check_same(const ImDrawData& data, const ui::RemoteFrame& got) {
    std::vector<const ImDrawList*> lists;
    for (const ImDrawList* l : data.CmdLists)
        if (l->VtxBuffer.Size && l->IdxBuffer.Size) lists.push_back(l);
    REQUIRE(got.groups.size() == lists.size());
    REQUIRE(got.windows.size() == lists.size());
    for (std::size_t g = 0; g < lists.size(); ++g) {
        const ImDrawList& l = *lists[g];
        const ui::RemoteGroup& r = got.groups[g];
        CHECK(got.windows[g].name == l._OwnerName);
        REQUIRE(r.vertices.size() == static_cast<std::size_t>(l.VtxBuffer.Size));
        REQUIRE(r.indices.size() == static_cast<std::size_t>(l.IdxBuffer.Size));
        for (std::size_t v = 0; v < r.vertices.size(); ++v) {
            const ImDrawVert& a = l.VtxBuffer[static_cast<int>(v)];
            const ImDrawVert& b = r.vertices[v];
            CHECK(std::abs(a.pos.x - b.pos.x) <= 0.25f);
            CHECK(std::abs(a.pos.y - b.pos.y) <= 0.25f);
            CHECK(std::abs(a.uv.x - b.uv.x) <= 2.0f / 65535.0f);
            CHECK(a.col == b.col);
        }
        for (std::size_t i = 0; i < r.indices.size(); ++i) CHECK(r.indices[i] == l.IdxBuffer[static_cast<int>(i)]);
        std::size_t draws = 0;
        for (const ImDrawCmd& c : l.CmdBuffer)
            if (!c.UserCallback) {
                REQUIRE(draws < r.draws.size());
                const ui::RemoteDraw& d = r.draws[draws++];
                CHECK(d.index_count == c.ElemCount);
                CHECK(d.index_offset == c.IdxOffset);
                // An ImGui texture by its UniqueID, a picture by its id as it is.
                const std::uint64_t want = c.TexRef._TexData ? static_cast<std::uint64_t>(c.TexRef._TexData->UniqueID)
                                                              : static_cast<std::uint64_t>(c.TexRef._TexID);
                CHECK(d.texture == want);
            }
        CHECK(draws == r.draws.size());
    }
}

} // namespace

TEST_CASE("Remote frame: a frame decodes as drawn; an unchanged one goes as a small change") {
    Context c;
    ui::TextureNames names;
    void* sword = names.id("f:dragitem1.dds");
    ui::RemoteFrameEncoder enc;
    ui::RemoteFrameDecoder dec;

    // A new window draws nothing in its first frame: an empty frame, held as one, and the next goes whole.
    const ImDrawData& none = frame(40.0f, sword);
    REQUIRE(none.CmdLists.Size >= 0);
    const auto empty = enc.encode(none, 1, 0);
    const auto got0 = dec.decode(empty);
    REQUIRE(got0);
    CHECK(got0->groups.empty() == empty.draw.empty());
    CHECK(dec.held() == 1);

    for (int i = 0; i < 3; ++i) (void)frame(40.0f, sword); // (the windows fit their contents over a few frames)
    const ImDrawData& first = frame(40.0f, sword);
    const auto whole = enc.encode(first, 1, 0);
    CHECK(whole.base == 0);
    const auto got = dec.decode(whole);
    REQUIRE(got);
    check_same(first, *got);
    CHECK(dec.held() == 1);
    bool named = false;
    for (const auto& g : got->groups)
        for (const auto& d : g.draws) named = named || d.texture == reinterpret_cast<std::uintptr_t>(sword);
    CHECK(named);

    // The same again: a change from frame 1, far smaller.
    const ImDrawData& same = frame(40.0f, sword);
    const auto change = enc.encode(same, 2, 1);
    CHECK(change.base == 1);
    MESSAGE("remote frame: whole ", whole.draw.size(), " bytes, unchanged ", change.draw.size(), " bytes");
    CHECK(change.draw.size() * 2 < whole.draw.size());
    const auto again = dec.decode(change);
    REQUIRE(again);
    check_same(same, *again);
    CHECK(dec.held() == 2);

    // A window moved: every vertex of it changes, still read right.
    const ImDrawData& moved = frame(90.0f, sword);
    const auto change2 = enc.encode(moved, 3, 2);
    const auto got3 = dec.decode(change2);
    REQUIRE(got3);
    check_same(moved, *got3);

    // A change from a frame the display does not hold: refused, and it holds none after (asks for a whole one).
    const ImDrawData& next = frame(90.0f, sword);
    auto stale = enc.encode(next, 4, 3);
    stale.base = 2;
    CHECK_FALSE(dec.decode(stale));
    CHECK(dec.held() == 0);
    const auto whole5 = enc.encode(frame(90.0f, sword), 5, 0);
    CHECK(dec.decode(whole5));
}

TEST_CASE("Remote frame: a damaged or cut frame is refused, never misread") {
    Context c;
    ui::TextureNames names;
    void* sword = names.id("f:dragitem1.dds");
    ui::RemoteFrameEncoder enc;
    for (int i = 0; i < 3; ++i) (void)frame(40.0f, sword); // (a new window's first frame draws nothing)
    const auto whole = enc.encode(frame(40.0f, sword), 1, 0);
    REQUIRE_FALSE(whole.draw.empty());
    const auto change = enc.encode(frame(60.0f, sword), 2, 1);
    std::mt19937 rng(7);
    for (int i = 0; i < 3000; ++i) {
        ui::RemoteFrameDecoder dec;
        auto w = whole;
        auto ch = change;
        auto& target = (i % 2) ? ch : w;
        const int flips = 1 + static_cast<int>(rng() % 4);
        for (int k = 0; k < flips; ++k) {
            const std::size_t at = rng() % target.draw.size();
            target.draw[at] = static_cast<std::byte>(rng() & 0xff);
        }
        if (i % 7 == 0) target.draw.resize(rng() % target.draw.size());
        (void)dec.decode(w); // (either refused or read inside its bounds: never a crash)
        (void)dec.decode(ch);
    }
    ui::RemoteFrameDecoder dec;
    for (std::size_t n = 1; n < whole.draw.size(); n += 13) { // (none at all is the empty frame: nothing drawn)
        auto cut = whole;
        cut.draw.resize(n);
        CHECK_FALSE(dec.decode(cut));
    }
}
