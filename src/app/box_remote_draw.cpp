#include "app/box_remote_draw.h"

#include <algorithm>
#include <cstring>

#include <imgui.h>
#include <imgui_internal.h>

#include "app/box_remote_ui.h"
#include "ui/texture_names.h"
#include "ui/ui_textures.h"

namespace hailstone::app {

namespace {

// The box's pixels as the renderer takes them: RGBA (an Alpha8 texture as white with that alpha).
void fill(ImTextureData& t, const BoxRemoteUi::Texture& from) {
    const std::size_t texels = std::size_t{from.width} * from.height;
    auto* to = static_cast<unsigned char*>(t.GetPixels());
    if (from.format == net::box::UiTextureFormat::Alpha8) {
        for (std::size_t i = 0; i < texels; ++i) {
            to[i * 4 + 0] = to[i * 4 + 1] = to[i * 4 + 2] = 255;
            to[i * 4 + 3] = static_cast<unsigned char>(from.pixels[i]);
        }
    } else {
        std::memcpy(to, from.pixels.data(), texels * 4);
    }
}

} // namespace

BoxRemoteDraw::~BoxRemoteDraw() {
    // (after the ImGui context, whose renderer destroyed them: nothing to unregister)
    if (!ImGui::GetCurrentContext()) return;
    for (auto& [id, m] : made_) ImGui::UnregisterUserTexture(m.texture.get());
    for (auto& t : retiring_) ImGui::UnregisterUserTexture(t.get());
}

void BoxRemoteDraw::retire(std::unique_ptr<ImTextureData> t) {
    if (t->Status == ImTextureStatus_Destroyed || t->TexID == ImTextureID_Invalid) {
        ImGui::UnregisterUserTexture(t.get()); // (never made on the GPU)
        return;
    }
    // A destroy planned by its owner: without WantDestroyNextFrame ImGui takes the renderer's destroy for one of its own
    // (a lost device) and asks for the texture again at its next frame (ImTextureDataUpdateNewFrame), and the renderer
    // would make it from pixels let go of. Its pixels stay until it goes (reap): a destroy may wait a few frames.
    t->WantDestroyNextFrame = true;
    t->SetStatus(ImTextureStatus_WantDestroy);
    retiring_.push_back(std::move(t));
}

void BoxRemoteDraw::reap() {
    // Once the renderer has destroyed one (after the frames that may use it), it goes.
    std::erase_if(retiring_, [](const std::unique_ptr<ImTextureData>& t) {
        if (t->Status != ImTextureStatus_Destroyed) return false;
        ImGui::UnregisterUserTexture(t.get());
        return true;
    });
}

void BoxRemoteDraw::clear() {
    for (auto& [id, m] : made_) retire(std::move(m.texture));
    made_.clear();
    reap();
}

bool BoxRemoteDraw::sync(const BoxRemoteUi& remote) {
    reap();
    bool changed = false;
    for (auto it = made_.begin(); it != made_.end();) {
        if (remote.texture(it->first)) {
            ++it;
            continue;
        }
        retire(std::move(it->second.texture));
        it = made_.erase(it);
        changed = true;
    }
    for (const auto& [id, from] : remote.textures()) {
        Made& m = made_[id];
        if (m.texture && m.revision == from.revision) continue;
        changed = true;
        const int w = static_cast<int>(from.width), h = static_cast<int>(from.height);
        if (!m.texture || m.texture->Width != w || m.texture->Height != h) {
            if (m.texture) retire(std::move(m.texture));
            m.texture = std::make_unique<ImTextureData>();
            m.texture->Create(ImTextureFormat_RGBA32, w, h); // (status: made at the renderer's next frame)
            ImGui::RegisterUserTexture(m.texture.get());
        }
        fill(*m.texture, from);
        m.revision = from.revision;
        if (m.texture->Status == ImTextureStatus_OK) {
            // Changed in place: the whole of it again (a font page's growth is rare; its rows are small).
            ImTextureRect all{0, 0, static_cast<unsigned short>(w), static_cast<unsigned short>(h)};
            m.texture->Updates.resize(0);
            m.texture->Updates.push_back(all);
            m.texture->UpdateRect = all;
            m.texture->SetStatus(ImTextureStatus_WantUpdates);
        }
    }
    return changed;
}

void BoxRemoteDraw::draw(ImDrawList& list, const BoxRemoteUi& remote, ui::UiTextures* pictures, bool top) {
    if (!top) left_out_ = 0; // (the under pass comes first each frame)
    const auto& frame = remote.last();
    if (!frame) return;
    for (const ui::RemoteGroup& g : frame->groups) {
        const bool group_top = std::ranges::any_of(frame->windows, [&](const net::box::UiWindow& w) {
            return w.group == g.id && w.top;
        });
        if (group_top != top) continue;
        for (const ui::RemoteDraw& d : g.draws) {
            if (d.index_count == 0) continue;
            // Its texture: a picture the box named, loaded here by name, or one of the box's own made here.
            ImTextureRef ref;
            if (ui::TextureNames::named(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(d.texture)))) {
                const std::string* name = remote.name(d.texture);
                const auto* t = name && pictures ? pictures->resolve(*name) : nullptr;
                if (!t || !t->id) {
                    ++left_out_;
                    continue;
                }
                ref = ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(t->id)));
            } else {
                const auto found = made_.find(static_cast<std::uint32_t>(d.texture));
                if (found == made_.end() || !found->second.texture) {
                    ++left_out_;
                    continue;
                }
                ref = found->second.texture->GetTexRef();
            }
            // The vertices its indices reach, copied in; its indices made the list's.
            std::uint32_t lo = UINT32_MAX, hi = 0;
            for (std::uint32_t k = d.index_offset; k < d.index_offset + d.index_count; ++k) {
                lo = std::min(lo, g.indices[k]);
                hi = std::max(hi, g.indices[k]);
            }
            const std::uint32_t count = hi - lo + 1;
            if (count > 65535) { // (one draw past 16-bit indices: ImGui splits its own long before)
                ++left_out_;
                continue;
            }
            list.PushTexture(ref);
            list.PushClipRect(ImVec2(d.clip[0], d.clip[1]), ImVec2(d.clip[2], d.clip[3]));
            list.PrimReserve(static_cast<int>(d.index_count), static_cast<int>(count));
            const ImDrawIdx base = static_cast<ImDrawIdx>(list._VtxCurrentIdx);
            std::copy_n(g.vertices.begin() + static_cast<std::ptrdiff_t>(d.vertex_offset + lo), count,
                        list._VtxWritePtr);
            list._VtxWritePtr += count;
            for (std::uint32_t k = d.index_offset; k < d.index_offset + d.index_count; ++k)
                *list._IdxWritePtr++ = static_cast<ImDrawIdx>(base + (g.indices[k] - lo));
            list._VtxCurrentIdx += count;
            list.PopClipRect();
            list.PopTexture();
        }
    }
}

} // namespace hailstone::app
