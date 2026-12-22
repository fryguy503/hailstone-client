// The remote windows' draw frames (ui/remote_frame.h). The box's side calls netImgui's own conversion and delta
// compression (MIT, github.com/sammyfreg/netImgui, 264e5f4a: NetImgui_CmdPackets_DrawFrame.cpp); the display's side
// reads netImgui's packed command here with bounds checks of its own, after its DecompressData and the server's
// ProcessCmdDrawFrame (THIRD_PARTY.md).
#include "ui/remote_frame.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include <imgui_internal.h>

#include "NetImgui_Shared.h"
#include "NetImgui_CmdPackets.h"
#include "NetImgui_CmdPackets_DrawFrame.h"

namespace hailstone::ui {

namespace ni = NetImgui::Internal;

namespace {

void free_frame(void* frame) {
    if (frame) ImGui::MemFree(frame);
}

std::size_t words(std::size_t bytes) { return (bytes + 7) / 8; }

// An offset pointer of netImgui's, at `field` bytes into the command: where it points (bytes into the command), or
// nullopt when it is no offset or points outside it, or off an 8-byte boundary.
std::optional<std::size_t> target(std::span<const std::byte> blob, std::size_t field) {
    if (field > blob.size() || blob.size() - field < 8) return std::nullopt;
    std::uint64_t v = 0;
    std::memcpy(&v, blob.data() + field, 8);
    if ((v & 1u) == 0) return std::nullopt; // (a pointer: never on the wire)
    v &= ~std::uint64_t{1};
    if (v % 8 != 0 || v > blob.size() - field) return std::nullopt;
    return field + static_cast<std::size_t>(v);
}

// One of a group's three streams (`count` words) into `out`: whole from the command at `at`, or, compressed, the
// last frame's words (`prev`) with netImgui's blocks of changes over them (DecompressData's form: per block, two
// 32-bit counts, words kept then words given). False when it does not fit the command.
bool read_stream(std::span<const std::byte> blob, std::size_t at, std::size_t count, bool compressed,
                 const std::vector<std::uint64_t>* prev, std::vector<std::uint64_t>& out) {
    // (sizes checked before anything is made: a damaged count asks for no large buffer)
    if (at > blob.size()) return false;
    const std::size_t given = (blob.size() - at) / 8; // the words the command still holds
    if (!compressed) {
        if (given < count) return false;
        out.assign(count, 0);
        if (count) std::memcpy(out.data(), blob.data() + at, count * 8);
        return true;
    }
    // Words past the last frame's can only come from the command.
    const std::size_t kept = prev ? std::min(prev->size(), count) : 0;
    if (count - kept > given) return false;
    out.assign(count, 0);
    if (prev) std::copy_n(prev->begin(), kept, out.begin());
    std::size_t n = 0;
    while (n < count) {
        if (at > blob.size() || blob.size() - at < 8) return false;
        std::uint32_t block[2];
        std::memcpy(block, blob.data() + at, 8);
        at += 8;
        if (block[0] == 0 && block[1] == 0) return false; // (no progress: never made)
        if (block[0] > count - n) return false;
        n += block[0];
        if (block[1] > count - n || (blob.size() - at) / 8 < block[1]) return false;
        if (block[1]) std::memcpy(out.data() + n, blob.data() + at, std::size_t{block[1]} * 8);
        n += block[1];
        at += std::size_t{block[1]} * 8;
    }
    return true;
}

} // namespace

RemoteFrameEncoder::~RemoteFrameEncoder() { reset(); }

void RemoteFrameEncoder::reset() {
    free_frame(last_);
    last_ = nullptr;
    last_number_ = 0;
}

net::box::UiFrame RemoteFrameEncoder::encode(const ImDrawData& data, std::uint64_t number, std::uint64_t base) {
    // Lists with nothing to draw are left out: netImgui's SetAndIncreaseDataPointer writes a word before an empty
    // stream (an earlier group's last).
    ImDrawData drawn;
    drawn.Valid = true;
    drawn.DisplayPos = data.DisplayPos;
    drawn.DisplaySize = data.DisplaySize;
    drawn.FramebufferScale = data.FramebufferScale;
    net::box::UiFrame out;
    out.number = number;
    for (ImDrawList* list : data.CmdLists) {
        if (list->VtxBuffer.Size == 0 || list->IdxBuffer.Size == 0) continue;
        drawn.CmdLists.push_back(list);
        drawn.TotalVtxCount += list->VtxBuffer.Size;
        drawn.TotalIdxCount += list->IdxBuffer.Size;
        net::box::UiWindow w;
        w.group = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(list->_OwnerName)); // (netImgui's id)
        w.name = list->_OwnerName ? list->_OwnerName : "";
        if (const ImGuiWindow* win = list->_OwnerName ? ImGui::FindWindowByName(list->_OwnerName) : nullptr) {
            w.x = win->Pos.x;
            w.y = win->Pos.y;
            w.w = win->Size.x;
            w.h = win->Size.y;
            w.mouse = (win->Flags & ImGuiWindowFlags_NoMouseInputs) == 0;
            const ImGuiWindow* root = win->RootWindow ? win->RootWindow : win;
            w.top = (root->Flags & (ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_ChildMenu)) != 0 ||
                    (top_ && top_(root->Name));
        }
        out.windows.push_back(std::move(w));
    }
    // Nothing drawn (no box window open, or a new window's first frame): an empty command, not netImgui's, whose
    // header's group pointer an empty group table would overwrite (the empty-stream write above). The next goes whole.
    if (drawn.CmdLists.empty()) {
        free_frame(last_);
        last_ = nullptr;
        last_number_ = number;
        return out;
    }
    auto* now = ni::ConvertToCmdDrawFrame(&drawn, ImGui::GetMouseCursor());
    now->mFrameIndex = number;
    auto* last = static_cast<ni::CmdDrawFrame*>(last_);
    ni::CmdDrawFrame* send = now;
    if (last && base != 0 && base == last_number_) {
        send = ni::CompressCmdDrawFrame(last, now);
        out.base = base;
    } else {
        now->mCompressed = false;
    }
    send->ToOffsets();
    const auto* bytes = reinterpret_cast<const std::byte*>(send);
    out.draw.assign(bytes, bytes + send->mSize);
    if (send != now) free_frame(send);
    else now->ToPointers();
    free_frame(last_);
    last_ = now;
    last_number_ = number;
    return out;
}

void RemoteFrameDecoder::reset() {
    last_.clear();
    held_ = 0;
}

std::optional<RemoteFrame> RemoteFrameDecoder::decode(const net::box::UiFrame& frame) {
    auto fail = [this]() -> std::optional<RemoteFrame> {
        reset();
        return std::nullopt;
    };
    const std::span<const std::byte> blob(frame.draw);
    if (blob.empty()) { // (nothing drawn: RemoteFrameEncoder::encode)
        if (frame.base != 0) return fail();
        RemoteFrame empty;
        empty.number = frame.number;
        last_.clear();
        held_ = frame.number;
        return empty;
    }
    ni::CmdDrawFrame head;
    if (blob.size() < sizeof head || blob.size() > kMaxFrameBytes) return fail();
    std::memcpy(static_cast<void*>(&head), blob.data(), sizeof head);
    if (head.mType != ni::CmdHeader::eCommands::DrawFrame || head.mSize != blob.size()) return fail();
    const bool compressed = head.mCompressed != 0;
    // A change applies to the frame held, and only to it.
    if (compressed != (frame.base != 0) || (compressed && (frame.base != held_ || held_ == 0))) return fail();
    if (head.mDrawGroupCount > kMaxGroups) return fail();
    const auto field_of = [](const void* base, const void* field) {
        return static_cast<std::size_t>(static_cast<const char*>(field) - static_cast<const char*>(base));
    };
    const auto groups_at = target(blob, field_of(&head, &head.mpDrawGroups));
    if (!groups_at || (blob.size() - *groups_at) / sizeof(ni::ImguiDrawGroup) < head.mDrawGroupCount) return fail();

    RemoteFrame out;
    out.number = frame.number;
    std::copy_n(head.mDisplayArea, 4, out.display);
    out.windows = frame.windows;
    out.keyboard = frame.keyboard;
    out.cursor = frame.cursor;
    std::vector<RawGroup> raw(head.mDrawGroupCount);
    for (std::uint32_t i = 0; i < head.mDrawGroupCount; ++i) {
        const std::size_t at = *groups_at + i * sizeof(ni::ImguiDrawGroup);
        ni::ImguiDrawGroup g;
        std::memcpy(static_cast<void*>(&g), blob.data() + at, sizeof g);
        if (g.mBytePerIndex != 2 && g.mBytePerIndex != 4) return fail();
        if (g.mVerticeCount > kMaxFrameBytes / sizeof(ni::ImguiVert) || g.mIndiceCount > kMaxFrameBytes / 4 ||
            g.mDrawCount > kMaxFrameBytes / sizeof(ni::ImguiDraw))
            return fail();
        const RawGroup* prev = nullptr;
        if (compressed && g.mDrawGroupIdxPrev != ni::ImguiDrawGroup::kInvalidDrawGroup) {
            if (g.mDrawGroupIdxPrev >= last_.size()) return fail();
            prev = &last_[g.mDrawGroupIdxPrev];
        }
        RawGroup& r = raw[i];
        r.id = g.mGroupID;
        r.index_bytes = g.mBytePerIndex;
        r.reference[0] = g.mReferenceCoord[0];
        r.reference[1] = g.mReferenceCoord[1];
        r.vertex_count = g.mVerticeCount;
        r.index_count = g.mIndiceCount;
        r.draw_count = g.mDrawCount;
        const auto indices_at = target(blob, at + field_of(&g, &g.mpIndices));
        const auto vertices_at = target(blob, at + field_of(&g, &g.mpVertices));
        const auto draws_at = target(blob, at + field_of(&g, &g.mpDraws));
        if (!indices_at || !vertices_at || !draws_at) return fail();
        if (!read_stream(blob, *indices_at, words(std::size_t{r.index_count} * r.index_bytes), compressed,
                         prev ? &prev->indices : nullptr, r.indices) ||
            !read_stream(blob, *vertices_at, words(std::size_t{r.vertex_count} * sizeof(ni::ImguiVert)), compressed,
                         prev ? &prev->vertices : nullptr, r.vertices) ||
            !read_stream(blob, *draws_at, words(std::size_t{r.draw_count} * sizeof(ni::ImguiDraw)), compressed,
                         prev ? &prev->draws : nullptr, r.draws))
            return fail();

        // As ImGui's again (the netImgui server's ProcessCmdDrawFrame), each index and draw inside its group.
        RemoteGroup& group = out.groups.emplace_back();
        group.id = r.id;
        constexpr float kPosMin = static_cast<float>(ni::ImguiVert::kPosRange_Min);
        constexpr float kPosMax = static_cast<float>(ni::ImguiVert::kPosRange_Max);
        group.vertices.resize(r.vertex_count);
        const auto* vbytes = reinterpret_cast<const std::byte*>(r.vertices.data());
        for (std::uint32_t v = 0; v < r.vertex_count; ++v) {
            ni::ImguiVert src;
            std::memcpy(static_cast<void*>(&src), vbytes + v * sizeof src, sizeof src);
            ImDrawVert& dst = group.vertices[v];
            dst.pos.x = static_cast<float>(src.mPos[0]) * (kPosMax - kPosMin) / 65535.0f + kPosMin + r.reference[0];
            dst.pos.y = static_cast<float>(src.mPos[1]) * (kPosMax - kPosMin) / 65535.0f + kPosMin + r.reference[1];
            dst.uv.x = static_cast<float>(src.mUV[0]) / 65535.0f;
            dst.uv.y = static_cast<float>(src.mUV[1]) / 65535.0f;
            dst.col = src.mColor;
        }
        group.indices.resize(r.index_count);
        const auto* ibytes = reinterpret_cast<const std::byte*>(r.indices.data());
        for (std::uint32_t k = 0; k < r.index_count; ++k) {
            std::uint32_t index = 0;
            if (r.index_bytes == 2) {
                std::uint16_t i16 = 0;
                std::memcpy(&i16, ibytes + k * 2, 2);
                index = i16;
            } else {
                std::memcpy(&index, ibytes + k * 4, 4);
            }
            group.indices[k] = index;
        }
        const auto* dbytes = reinterpret_cast<const std::byte*>(r.draws.data());
        for (std::uint32_t d = 0; d < r.draw_count; ++d) {
            ni::ImguiDraw src;
            std::memcpy(static_cast<void*>(&src), dbytes + d * sizeof src, sizeof src);
            if (src.mIdxOffset > r.index_count || src.mIdxCount > r.index_count - src.mIdxOffset) return fail();
            if (src.mVtxOffset > r.vertex_count) return fail();
            for (std::uint32_t k = src.mIdxOffset; k < src.mIdxOffset + src.mIdxCount; ++k)
                if (group.indices[k] >= r.vertex_count - src.mVtxOffset) return fail();
            RemoteDraw& draw = group.draws.emplace_back();
            draw.texture = src.mClientTexId;
            draw.index_count = src.mIdxCount;
            draw.vertex_offset = src.mVtxOffset;
            draw.index_offset = src.mIdxOffset;
            std::copy_n(src.mClipRect, 4, draw.clip);
        }
    }
    last_ = std::move(raw);
    held_ = frame.number;
    return out;
}

} // namespace hailstone::ui
