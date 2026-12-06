#pragma once

#include <cstdint>

#include <imgui.h>

#include "ui/texture_ids.h"

namespace hailstone::ui {

// The backend calls this after processing the frame's texture updates. Dynamic references must name a texture
// owned by this draw data before we dereference them. Raw IDs must come from Hailstone's live descriptor pools.
template <class BackendDescriptor>
ImTextureID imgui_draw_texture(const ImTextureRef& ref, const ImVector<ImTextureData*>* textures,
                               BackendDescriptor backend_descriptor) {
    if (!ref._TexData) {
        const auto id = static_cast<std::uintptr_t>(ref._TexID);
        if (id != ref._TexID || !texture_id_live(reinterpret_cast<const void*>(id))) return ImTextureID_Invalid;
        return ref._TexID;
    }
    if (!textures || !textures->contains(ref._TexData)) return ImTextureID_Invalid;
    const ImTextureData& texture = *ref._TexData;
    // A page already scheduled for destruction must not extend its GPU lifetime by entering another submission.
    if (texture.Status != ImTextureStatus_OK) return ImTextureID_Invalid;
    const ImTextureID descriptor = backend_descriptor(texture);
    return descriptor == texture.TexID ? descriptor : ImTextureID_Invalid;
}

} // namespace hailstone::ui
