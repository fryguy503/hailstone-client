// Upscaler providers (render/upscaler_provider.h, sdk/hailstone_upscaler.h): the requirements a provider adds to the
// Vulkan device and their checks, the names and the Options choices, finding the installed ones, and loading the
// example provider (plugins/example/upscaler) built as fixtures. No GPU: what runs on one (create, resize, evaluate)
// is checked by running the client with --upscaler example.
#include <doctest/doctest.h>

#include <fstream>
#include <stdexcept>

#include "platform/shared_library.h"
#include "render/temporal.h"
#include "render/upscaler_provider.h"
#include "scratch_dir.h"

using namespace hailstone::render;
using hailstone::test::ScratchDir;

TEST_CASE("MetalFX accepts compact prepared motion only without frame generation") {
    CHECK(metal_compact_motion(Upscaler::External, "metalfx", false));
    CHECK_FALSE(metal_compact_motion(Upscaler::External, "metalfx", true));
    CHECK_FALSE(metal_compact_motion(Upscaler::External, "example", false));
    CHECK_FALSE(metal_compact_motion(Upscaler::Taa, "metalfx", false));
    CHECK_FALSE(metal_compact_motion(Upscaler::Fsr3, "metalfx", false));
}

namespace {
const std::filesystem::path kFixtures = HAILSTONE_TEST_UPSCALERS_DIR;

void touch(const std::filesystem::path& p) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p) << "x";
}

VKAPI_ATTR void VKAPI_CALL unused_device_function() {}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL test_device_proc_addr(VkDevice, const char*) {
    // The example checks that these functions resolve but calls neither during create or destroy.
    return &unused_device_function;
}
} // namespace

TEST_CASE("upscaler provider features: added beside the client's, missing ones named") {
    DeviceFeatures client;
    client.f2.features.samplerAnisotropy = VK_TRUE;
    client.f13.dynamicRendering = VK_TRUE;
    DeviceFeatures wanted;
    wanted.f2.features.shaderInt64 = VK_TRUE;
    wanted.f12.shaderInt8 = VK_TRUE;
    wanted.f13.shaderIntegerDotProduct = VK_TRUE;
    add_features(client, wanted);
    CHECK(client.f2.features.samplerAnisotropy == VK_TRUE); // the client's own stay
    CHECK(client.f13.dynamicRendering == VK_TRUE);
    CHECK(client.f2.features.shaderInt64 == VK_TRUE);
    CHECK(client.f12.shaderInt8 == VK_TRUE);
    CHECK(client.f13.shaderIntegerDotProduct == VK_TRUE);
    CHECK(client.f2.features.geometryShader == VK_FALSE); // nothing else turned on
    CHECK(client.f12.bufferDeviceAddress == VK_FALSE);

    // The chain is the four structs in order, also in a copy.
    const DeviceFeatures copy = client;
    CHECK(copy.f2.pNext == &copy.f11);
    CHECK(copy.f11.pNext == &copy.f12);
    CHECK(copy.f12.pNext == &copy.f13);
    CHECK(copy.f13.pNext == nullptr);

    DeviceFeatures have = wanted;
    CHECK(missing_features(wanted, have).empty());
    have.f12.shaderInt8 = VK_FALSE;
    have.f2.features.shaderInt64 = VK_FALSE;
    const auto missing = missing_features(wanted, have);
    REQUIRE(missing.size() == 2);
    CHECK(missing[0].starts_with("Vulkan 1.0 feature "));
    CHECK(missing[1].starts_with("Vulkan 1.2 feature "));
    // The first and the last field of each struct are walked too.
    DeviceFeatures edges;
    edges.f2.features.robustBufferAccess = VK_TRUE;
    edges.f2.features.inheritedQueries = VK_TRUE;
    edges.f11.storageBuffer16BitAccess = VK_TRUE;
    edges.f11.shaderDrawParameters = VK_TRUE;
    edges.f12.samplerMirrorClampToEdge = VK_TRUE;
    edges.f12.subgroupBroadcastDynamicId = VK_TRUE;
    edges.f13.robustImageAccess = VK_TRUE;
    edges.f13.maintenance4 = VK_TRUE;
    CHECK(missing_features(edges, DeviceFeatures{}).size() == 8);
    DeviceFeatures sum;
    add_features(sum, edges);
    CHECK(missing_features(edges, sum).empty());
}

TEST_CASE("upscaler provider features: a provider's own extension structs, gathered after the four") {
    // XeSS's way: a struct of its own (mutableDescriptorType has no core field) put in the middle of the chain.
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutable_type{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT};
    mutable_type.mutableDescriptorType = VK_TRUE;
    VkPhysicalDeviceShaderIntegerDotProductFeatures other{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES};
    DeviceFeatures f;
    mutable_type.pNext = f.f2.pNext;
    f.f2.pNext = &mutable_type;
    f.f13.pNext = &other;
    REQUIRE(gather_extra_features(f));
    CHECK(f.f2.pNext == &f.f11);
    CHECK(f.f13.pNext == &mutable_type);
    CHECK(mutable_type.pNext == &other);
    CHECK(other.pNext == nullptr);
    CHECK(f.extra == &mutable_type);
    // They go into the device's chain after the client's four, and stay in a copy.
    DeviceFeatures device;
    add_features(device, f);
    CHECK(device.f13.pNext == &mutable_type);
    const DeviceFeatures copy = device;
    CHECK(copy.f13.pNext == &mutable_type);
    // None: the four alone.
    DeviceFeatures plain;
    REQUIRE(gather_extra_features(plain));
    CHECK(plain.f13.pNext == nullptr);
    // A second Vulkan 1.2 struct is refused (the spec forbids two of a type in one chain).
    VkPhysicalDeviceVulkan12Features second{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    DeviceFeatures twice;
    twice.f13.pNext = &second;
    CHECK_FALSE(gather_extra_features(twice));
    // A chain that loops is refused.
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT a{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT};
    VkPhysicalDeviceShaderIntegerDotProductFeatures b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES};
    a.pNext = &b;
    b.pNext = &a;
    DeviceFeatures loops;
    loops.f13.pNext = &a;
    CHECK_FALSE(gather_extra_features(loops));
}

TEST_CASE("upscaler provider extensions: the missing ones") {
    CHECK(missing_names({"VK_A", "VK_B"}, {"VK_B", "VK_C"}) == std::vector<std::string>{"VK_A"});
    CHECK(missing_names({}, {"VK_A"}).empty());
}

TEST_CASE("upscaler provider names and display.upscaler") {
    CHECK(upscaler_provider_name_ok("xess"));
    CHECK(upscaler_provider_name_ok("fsr4"));
    CHECK_FALSE(upscaler_provider_name_ok("taa")); // the client's own values
    CHECK_FALSE(upscaler_provider_name_ok("fsr3"));
    CHECK_FALSE(upscaler_provider_name_ok("fsr1"));
    CHECK_FALSE(upscaler_provider_name_ok("off"));
    CHECK_FALSE(upscaler_provider_name_ok("fast"));
    CHECK_FALSE(upscaler_provider_name_ok("../xess"));
    CHECK_FALSE(upscaler_provider_name_ok("a/b"));
    CHECK_FALSE(upscaler_provider_name_ok(""));

    CHECK(upscaler_from_setting("xess") == Upscaler::External);
    CHECK(upscaler_from_setting("taa") == Upscaler::Taa);
    CHECK(upscaler_from_setting("fsr3") == Upscaler::Fsr3);
    CHECK(upscaler_from_setting("fsr1") == Upscaler::Fsr1);
    CHECK(upscaler_from_setting("fast") == Upscaler::Fsr1);
    CHECK(upscaler_from_setting("off") == Upscaler::Fsr1); // drawn as FSR 1 at full size (render/temporal.h)
    CHECK(upscaler_from_setting("") == Upscaler::Fsr1);
    CHECK(upscaler_from_setting("no such/thing") == Upscaler::Fsr1);
    // parse_upscaler itself still takes an unknown name for FSR 1.
    CHECK(parse_upscaler("xess") == Upscaler::Fsr1);
}

TEST_CASE("upscaler choices: the installed providers after FSR 3.1") {
    const std::vector<std::string> providers{"dlss", "xess"};
    CHECK(upscaler_choice("off", providers) == 0);
    CHECK(upscaler_choice("fsr3", providers) == 3);
    CHECK(upscaler_choice("fast", providers) == kFastUpscaleChoice);
    CHECK(upscaler_choice("dlss", providers) == kFirstProviderChoice);
    CHECK(upscaler_choice("xess", providers) == kFirstProviderChoice + 1);
    CHECK(upscaler_choice("fsr4", providers) == 1); // not installed: as any unknown value
    CHECK(upscaler_choice_name(kFirstProviderChoice, providers) == "dlss");
    CHECK(upscaler_choice_name(kFirstProviderChoice + 1, providers) == "xess");
    CHECK(upscaler_choice_name(kFirstProviderChoice + 2, providers) == "fsr1"); // out of range
    CHECK(upscaler_choice_name(kFirstProviderChoice) == "fsr1");               // none installed
    CHECK(upscaler_choice_name(3, providers) == "fsr3");
}

TEST_CASE("upscaler choices: a renderer's own come before the add-ons") {
    const std::vector<BuiltInUpscaler> own{{"metalfx", "Apple MetalFX"}};
    CHECK(upscaler_choices_after_client(own, {"metalfx", "xess"}) == std::vector<std::string>{"metalfx", "xess"});
    CHECK(upscaler_choices_after_client(own, {}) == std::vector<std::string>{"metalfx"});
    CHECK(upscaler_choices_after_client({}, {"xess"}) == std::vector<std::string>{"xess"});
    // Named as an add-on is: a renderer without it goes on with the client's own (temporal.h provider_fallback).
    CHECK(upscaler_from_setting("metalfx") == Upscaler::External);
    CHECK(upscaler_choice("metalfx", {"metalfx"}) == kFirstProviderChoice);
}

TEST_CASE("upscaler provider: one built into a renderer is no add-on") {
    struct BuiltIn final : UpscalerProvider {
        BuiltIn() : UpscalerProvider("own", "The Renderer's Own") {}
        bool create(const HailstoneUpscalerDevice&) override { return true; }
    } own;
    CHECK(own.built_in());
    CHECK(own.name() == "own");
    CHECK(own.label() == "The Renderer's Own");
    CHECK_FALSE(own.sharpens()); // the client's sharpening runs after it
    CHECK(own.max_upscale() == 0.0f);
    CHECK_FALSE(own.interpolates());
    REQUIRE(own.create({}));
    CHECK(own.ui_contributions().empty());
    CHECK_FALSE(own.evaluate({})); // what it does not take over says no

    std::string error;
    const auto addon = UpscalerProvider::load(kFixtures, "example", error);
    REQUIRE_MESSAGE(addon, error);
    CHECK_FALSE(addon->built_in());
}

TEST_CASE("installed upscaler providers: folders with a library of their name") {
    ScratchDir dir("upscalers");
    const std::string suffix(hailstone::platform::shared_library_suffix());
    touch(dir.path() / "xess" / ("xess" + suffix));
    touch(dir.path() / "dlss" / ("dlss" + suffix));
    touch(dir.path() / "dlss" / ("nvngx_dlss" + suffix)); // its runtime beside it
    touch(dir.path() / "empty" / "readme.txt");             // no library of its name
    touch(dir.path() / "taa" / ("taa" + suffix));           // a name the client keeps
    touch(dir.path() / ("loose" + suffix));                 // not in a folder
    CHECK(installed_upscaler_providers(dir.path()) == std::vector<std::string>{"dlss", "xess"});
    CHECK(installed_upscaler_providers(dir.path() / "missing").empty());
    CHECK(upscaler_provider_library(dir.path(), "xess") == dir.path() / "xess" / ("xess" + suffix));
}

TEST_CASE("upscaler provider: the example loads, and its table is read") {
    std::string error;
    auto p = UpscalerProvider::load(kFixtures, "example", error);
    REQUIRE_MESSAGE(p, error);
    CHECK(p->name() == "example");
    CHECK(p->label() == "Example (linear blit)");
    CHECK(p->loaded_folder() == kFixtures / "example");
    CHECK_FALSE(p->sharpens());
    std::vector<std::string> extensions{"VK_KHR_surface"};
    std::uint32_t min_api = 0;
    CHECK(p->instance_requirements(extensions, min_api));
    CHECK(extensions == std::vector<std::string>{"VK_KHR_surface"}); // it adds none
    CHECK(min_api == VK_MAKE_API_VERSION(0, 1, 3, 0));
    // Not created: resize and evaluate say no, destroy does nothing.
    CHECK_FALSE(p->resize({640, 360}, {1280, 720}));
    HailstoneUpscalerFrame f{};
    CHECK_FALSE(p->evaluate(f));
    p->destroy();
}

TEST_CASE("upscaler provider: UI contributions exist only while the provider is created") {
    std::string error;
    auto provider = UpscalerProvider::load(kFixtures, "example", error);
    REQUIRE_MESSAGE(provider, error);
    CHECK(provider->ui_contributions().empty());

    HailstoneUpscalerDevice device{};
    device.size = sizeof(device);
    device.get_device_proc_addr = reinterpret_cast<void*>(&test_device_proc_addr);
    REQUIRE(provider->create(device));
    const auto entries = provider->ui_contributions();
    REQUIRE(entries.size() == 1);
    REQUIRE(entries[0] != nullptr);
    CHECK(std::string_view(entries[0]->window) == "OptionsWindow");
    CHECK(std::string_view(entries[0]->target) == "section:graphics");

    provider->destroy();
    CHECK(provider->ui_contributions().empty());
}

TEST_CASE("upscaler provider: what keeps one out") {
    std::string error;
    CHECK_FALSE(UpscalerProvider::load(kFixtures, "refuse", error));
    CHECK(error.find("said no") != std::string::npos);
    CHECK_FALSE(UpscalerProvider::load(kFixtures, "newer", error));
    CHECK(error.find("newer Hailstone") != std::string::npos);
    CHECK_FALSE(UpscalerProvider::load(kFixtures, "missing", error));
    CHECK(error.find("not installed") != std::string::npos);
    CHECK_FALSE(UpscalerProvider::load(kFixtures, "../refuse", error));
    CHECK(error.find("not a provider's name") != std::string::npos);
    {
        ScratchDir dir("upscalers-bad");
        const std::string suffix(hailstone::platform::shared_library_suffix());
        touch(dir.path() / "junk" / ("junk" + suffix)); // not a library
        CHECK_FALSE(UpscalerProvider::load(dir.path(), "junk", error));
        CHECK(error.find("did not load") != std::string::npos);
    }
    // The client's own upscalers load nothing; a provider that is not there is nullptr (logged).
    CHECK_FALSE(load_upscaler_setting("taa", kFixtures));
    CHECK_FALSE(load_upscaler_setting("fsr1", kFixtures));
    CHECK_FALSE(load_upscaler_setting("missing", kFixtures));
    CHECK(load_upscaler_setting("example", kFixtures));
}

// The loader under SharedLibrary (and the compiled plugins'): on Windows LoadLibraryExW with the library's folder and
// the safe system folders only, set for the whole process by restrict_dll_search as main does. The example provider
// (beside its fixtures) and the client's own DLLs still load after that.
TEST_CASE("shared library: the raw loader, and loading after the DLL search is restricted") {
    hailstone::platform::restrict_dll_search();
    std::string error;
    CHECK(hailstone::platform::load_library(kFixtures / "missing" / "nothing.bin", &error) == nullptr);
    CHECK_FALSE(error.empty());
    CHECK(hailstone::platform::library_symbol(nullptr, "x") == nullptr);
    hailstone::platform::unload_library(nullptr); // nothing
    const std::string suffix(hailstone::platform::shared_library_suffix());
    void* lib = hailstone::platform::load_library(kFixtures / "example" / ("example" + suffix), &error);
    REQUIRE_MESSAGE(lib, error);
    CHECK(hailstone::platform::library_symbol(lib, HAILSTONE_UPSCALER_ENTRY) != nullptr);
    CHECK(hailstone::platform::library_symbol(lib, "no_such_export") == nullptr);
    hailstone::platform::unload_library(lib);
    auto p = UpscalerProvider::load(kFixtures, "example", error);
    CHECK_MESSAGE(p, error);
}

namespace {
struct FakeProvider {
    std::string name_ = "fake";
    const std::string& name() const { return name_; }
};
// Like VkContext: neither copied nor moved, so it is made in place through every return.
struct Pinned {
    explicit Pinned(bool with) : with_provider(with) {}
    Pinned(const Pinned&) = delete;
    Pinned& operator=(const Pinned&) = delete;
    bool with_provider;
};
} // namespace

TEST_CASE("upscaler provider fallback: a start that throws with the provider starts again without it") {
    int calls = 0;
    auto make = [&calls](bool refuse) {
        return [&calls, refuse](std::unique_ptr<FakeProvider> p) {
            ++calls;
            if (p && refuse) throw std::runtime_error("vkCreateDevice: VK_ERROR_FEATURE_NOT_PRESENT");
            return Pinned(p != nullptr);
        };
    };
    SUBCASE("refused: made again with none") {
        const Pinned made = make_with_provider_fallback(std::make_unique<FakeProvider>(), make(true));
        CHECK_FALSE(made.with_provider);
        CHECK(calls == 2);
    }
    SUBCASE("accepted: made once with it") {
        const Pinned made = make_with_provider_fallback(std::make_unique<FakeProvider>(), make(false));
        CHECK(made.with_provider);
        CHECK(calls == 1);
    }
    SUBCASE("no provider: made once, and its own error is the caller's") {
        const Pinned made = make_with_provider_fallback(std::unique_ptr<FakeProvider>{}, make(true));
        CHECK_FALSE(made.with_provider);
        CHECK(calls == 1);
        auto failing = [](std::unique_ptr<FakeProvider>) -> Pinned { throw std::runtime_error("no GPU"); };
        CHECK_THROWS_AS(make_with_provider_fallback(std::unique_ptr<FakeProvider>{}, failing), std::runtime_error);
    }
}
