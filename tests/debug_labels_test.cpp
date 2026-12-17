#include <doctest/doctest.h>

#include "render/debug_labels.h"
#include "render/shadows.h"

#include <cstring>
#include <set>
#include <string>
#include <vector>

using namespace hailstone::render;

namespace {

// What the fake extension was asked, in order: "begin <name>", "end", "name <object name>".
std::vector<std::string> g_calls;
int g_handle_storage = 0; // any address: the fakes never use the handles

VKAPI_ATTR void VKAPI_CALL fake_begin(VkCommandBuffer, const VkDebugUtilsLabelEXT* label) {
    g_calls.push_back(std::string("begin ") + label->pLabelName);
}

VKAPI_ATTR void VKAPI_CALL fake_end(VkCommandBuffer) {
    g_calls.emplace_back("end");
}

VKAPI_ATTR VkResult VKAPI_CALL fake_name(VkDevice, const VkDebugUtilsObjectNameInfoEXT* info) {
    g_calls.push_back(std::string("name ") + info->pObjectName);
    return VK_SUCCESS;
}

const char* g_missing = nullptr; // the one function fake_get does not have

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fake_get(VkInstance, const char* name) {
    if (g_missing && std::strcmp(name, g_missing) == 0) return nullptr;
    if (std::strcmp(name, "vkCmdBeginDebugUtilsLabelEXT") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&fake_begin);
    if (std::strcmp(name, "vkCmdEndDebugUtilsLabelEXT") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&fake_end);
    if (std::strcmp(name, "vkSetDebugUtilsObjectNameEXT") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&fake_name);
    return nullptr;
}

template <typename Handle>
Handle fake_handle() {
    return reinterpret_cast<Handle>(&g_handle_storage);
}

// The fakes for one test case, and none again after it (the functions are the process's).
struct FakeDebugUtils {
    explicit FakeDebugUtils(bool on) {
        g_calls.clear();
        g_missing = nullptr;
        set_debug_utils(on ? load_debug_utils(&fake_get, fake_handle<VkInstance>()) : DebugUtilsApi{});
    }
    ~FakeDebugUtils() {
        set_debug_utils({});
        g_calls.clear();
    }
    FakeDebugUtils(const FakeDebugUtils&) = delete;
    FakeDebugUtils& operator=(const FakeDebugUtils&) = delete;
};

} // namespace

TEST_CASE("debug labels: the extension's functions are taken all together or not at all") {
    const FakeDebugUtils fakes(false);
    CHECK(load_debug_utils(&fake_get, fake_handle<VkInstance>()).loaded());
    CHECK_FALSE(load_debug_utils(nullptr, fake_handle<VkInstance>()).loaded());
    CHECK_FALSE(load_debug_utils(&fake_get, VK_NULL_HANDLE).loaded());
    for (const char* missing :
         {"vkCmdBeginDebugUtilsLabelEXT", "vkCmdEndDebugUtilsLabelEXT", "vkSetDebugUtilsObjectNameEXT"}) {
        g_missing = missing;
        const DebugUtilsApi api = load_debug_utils(&fake_get, fake_handle<VkInstance>());
        CHECK_FALSE(api.loaded());
        CHECK(api.begin_label == nullptr);
        CHECK(api.end_label == nullptr);
        CHECK(api.set_name == nullptr);
    }
    g_missing = nullptr;
}

TEST_CASE("debug labels: without the extension every call does nothing") {
    const FakeDebugUtils fakes(false);
    CHECK_FALSE(debug_utils_on());
    const auto cmd = fake_handle<VkCommandBuffer>();
    const auto device = fake_handle<VkDevice>();
    begin_debug_label(cmd, "zone");
    end_debug_label(cmd);
    { const DebugLabel label(cmd, "sun cascade 0"); }
    PassLabel pass;
    pass.open(cmd, "zone");
    CHECK(pass.close(cmd, "zone"));
    name_pipeline(device, fake_handle<VkPipeline>(), "zone");
    name_buffer(device, fake_handle<VkBuffer>(), "zone vertices");
    CHECK(g_calls.empty());
    // A half-loaded api is no api.
    DebugUtilsApi half;
    half.begin_label = &fake_begin;
    set_debug_utils(half);
    CHECK_FALSE(debug_utils_on());
    begin_debug_label(cmd, "zone");
    CHECK(g_calls.empty());
}

TEST_CASE("debug labels: a pass label is named as its timer row and closed by its mark") {
    const FakeDebugUtils fakes(true);
    REQUIRE(debug_utils_on());
    const auto cmd = fake_handle<VkCommandBuffer>();
    PassLabel pass;
    pass.open(cmd, "sun shadows");
    CHECK(std::strcmp(pass.name(), "sun shadows") == 0);
    {
        const DebugLabel cascade(cmd, shadow_layer_label(0));
    }
    CHECK(pass.close(cmd, "sun shadows"));
    CHECK(pass.name() == nullptr);
    // A mark with nothing open ends nothing.
    CHECK(pass.close(cmd, "cover and water maps"));
    CHECK(g_calls == std::vector<std::string>{"begin sun shadows", "begin sun cascade 0", "end", "end"});
}

TEST_CASE("debug labels: a pass whose mark is missing is closed by the next pass, and reported at a mark") {
    const FakeDebugUtils fakes(true);
    const auto cmd = fake_handle<VkCommandBuffer>();
    PassLabel pass;
    pass.open(cmd, "actors");
    pass.open(cmd, "spawns"); // the actors' mark was skipped
    CHECK_FALSE(pass.close(cmd, "flora"));
    CHECK(g_calls == std::vector<std::string>{"begin actors", "end", "begin spawns", "end"});
}

TEST_CASE("debug labels: a label left open in another command buffer is not ended in this one") {
    const FakeDebugUtils fakes(true);
    int other_storage = 0;
    const auto cmd = fake_handle<VkCommandBuffer>();
    const auto other = reinterpret_cast<VkCommandBuffer>(&other_storage);
    PassLabel pass;
    pass.open(other, "zone"); // a frame abandoned while recording
    pass.open(cmd, "sky");
    CHECK(pass.close(cmd, "sky"));
    pass.open(other, "zone");
    CHECK(pass.close(cmd, "zone"));
    CHECK(pass.name() == nullptr);
    CHECK(g_calls == std::vector<std::string>{"begin zone", "begin sky", "end", "begin zone"});
}

TEST_CASE("debug labels: after a reset, a reused command buffer gets no stray end") {
    const FakeDebugUtils fakes(true);
    const auto cmd = fake_handle<VkCommandBuffer>();
    PassLabel pass;
    pass.open(cmd, "zone"); // the frame is abandoned; its buffer is reset and recorded again
    pass.reset();
    CHECK(pass.name() == nullptr);
    pass.open(cmd, "sky");
    CHECK(pass.close(cmd, "sky"));
    CHECK(g_calls == std::vector<std::string>{"begin zone", "begin sky", "end"});
}

TEST_CASE("debug labels: objects are named once with the given names") {
    const FakeDebugUtils fakes(true);
    const auto device = fake_handle<VkDevice>();
    name_pipeline(device, fake_handle<VkPipeline>(), "zone opaque");
    name_shader_module(device, fake_handle<VkShaderModule>(), "zone.frag.spv");
    name_image(device, fake_handle<VkImage>(), fake_handle<VkImageView>(), "scene depth");
    name_buffer(device, fake_handle<VkBuffer>(), "zone vertices");
    // Nothing to name: no call.
    name_pipeline(device, VK_NULL_HANDLE, "zone");
    name_buffer(VK_NULL_HANDLE, fake_handle<VkBuffer>(), "zone");
    CHECK(g_calls == std::vector<std::string>{"name zone opaque", "name zone.frag.spv", "name scene depth",
                                              "name scene depth", "name zone vertices"});
}

TEST_CASE("debug labels: every shadow map layer has a label of its own") {
    std::set<std::string> names;
    for (std::uint32_t layer = 0; layer < kShadowLayers; ++layer) {
        const char* name = shadow_layer_label(layer);
        REQUIRE(name != nullptr);
        names.insert(name);
    }
    CHECK(names.size() == kShadowLayers);
    CHECK(std::string(shadow_layer_label(kCoverLayer)) == "cover map");
    CHECK(std::string(shadow_layer_label(kWaterLayer)) == "water map");
    CHECK(shadow_layer_label(kShadowLayers) != nullptr);
}
