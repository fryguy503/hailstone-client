#include "assets/animation_packs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <tuple>
#include <utility>

#include <cgltf.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "core/file_writer.h"
#include "core/float_chars.h"
#include "core/game_dir.h"
#include "core/log.h"
#include "core/pack_seal.h"
#include "core/path_utf8.h"

namespace hailstone::assets {
namespace {

std::string lower_ascii(std::string_view v) {
    std::string out(v);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string upper_ascii(std::string_view v) {
    std::string out(v);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

// Whether `v` starts with `prefix` (lower case) in any case.
bool starts_with_any_case(std::string_view v, std::string_view prefix) {
    return v.size() >= prefix.size() && lower_ascii(v.substr(0, prefix.size())) == prefix;
}

// A rule's or set's animation as kept: a `game:` name (any case) as `game:` and its code in upper case, as clip codes
// are; any other name as written, since an animation's name is exact.
std::string pack_animation_name(std::string_view n) {
    if (!starts_with_any_case(n, kPackGamePrefix)) return std::string(n);
    std::string_view code = n.substr(kPackGamePrefix.size());
    while (!code.empty() && std::isspace(static_cast<unsigned char>(code.front()))) code.remove_prefix(1);
    return std::string(kPackGamePrefix) + upper_ascii(code);
}

// A manifest's section names that are not clip codes: [clip <name>] and [set <name>].
constexpr std::string_view kClipSection = "clip ";
constexpr std::string_view kSetSection = "set ";

// EQ is Z up, glTF Y up: glTF (x, y, z) is EQ (x, -z, y) (assets/gltf_character.cpp's kToGltf, inverted).
const glm::mat3 kFromGltf = glm::transpose(
    glm::mat3(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)));

struct CgltfFree {
    void operator()(cgltf_data* d) const { cgltf_free(d); }
};

bool finite(const glm::mat4& m) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (!std::isfinite(m[c][r])) return false;
    return true;
}

// The rotation of a matrix whose columns may carry a scale.
glm::quat rotation_of(const glm::mat3& m) {
    glm::mat3 n = m;
    for (int c = 0; c < 3; ++c) {
        const float len = glm::length(n[c]);
        if (len > 0.0f) n[c] /= len;
    }
    return glm::normalize(glm::quat_cast(n));
}

glm::mat4 trs(const glm::vec3& t, const glm::quat& r, const glm::vec3& s) {
    return glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s);
}

// A node's own pose: its TRS, or its matrix split into one.
struct NodePose {
    glm::vec3 t{0.0f};
    glm::quat r{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 s{1.0f};
};

NodePose node_rest(const cgltf_node& n) {
    NodePose p;
    if (n.has_matrix) {
        const glm::mat4 m = glm::make_mat4(n.matrix);
        p.t = glm::vec3(m[3]);
        for (int c = 0; c < 3; ++c) p.s[c] = glm::length(glm::vec3(m[c]));
        p.r = rotation_of(glm::mat3(m));
        return p;
    }
    if (n.has_translation) p.t = glm::vec3(n.translation[0], n.translation[1], n.translation[2]);
    if (n.has_rotation) p.r = glm::normalize(glm::quat(n.rotation[3], n.rotation[0], n.rotation[1], n.rotation[2]));
    if (n.has_scale) p.s = glm::vec3(n.scale[0], n.scale[1], n.scale[2]);
    return p;
}

// One channel's keys, read once.
struct Channel {
    std::vector<float> times; // seconds
    std::vector<float> values; // 3 or 4 per key (x3 for a cubic spline: in tangent, value, out tangent)
    int width = 3;
    cgltf_interpolation_type interpolation = cgltf_interpolation_type_linear;
};

bool read_channel(const cgltf_animation_sampler& s, int width, Channel& out) {
    if (!s.input || !s.output) return false;
    out.width = width;
    out.interpolation = s.interpolation;
    out.times.resize(s.input->count);
    for (cgltf_size i = 0; i < s.input->count; ++i)
        if (!cgltf_accessor_read_float(s.input, i, &out.times[i], 1)) return false;
    const cgltf_size per = s.interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
    if (out.times.empty() || s.output->count != out.times.size() * per) return false;
    out.values.resize(s.output->count * static_cast<std::size_t>(width));
    for (cgltf_size i = 0; i < s.output->count; ++i)
        if (!cgltf_accessor_read_float(s.output, i, &out.values[i * static_cast<std::size_t>(width)],
                                       static_cast<cgltf_size>(width)))
            return false;
    for (float v : out.values)
        if (!std::isfinite(v)) return false;
    for (float v : out.times)
        if (!std::isfinite(v)) return false;
    return true;
}

// The channel's value at `t` seconds: held before the first key and after the last.
std::array<float, 4> sample(const Channel& c, float t) {
    std::array<float, 4> out{0.0f, 0.0f, 0.0f, 0.0f};
    const std::size_t w = static_cast<std::size_t>(c.width);
    const bool cubic = c.interpolation == cgltf_interpolation_type_cubic_spline;
    auto value = [&](std::size_t k, std::size_t i) { return c.values[(cubic ? k * 3 + 1 : k) * w + i]; };
    const std::size_t n = c.times.size();
    if (n == 1 || t <= c.times.front()) {
        for (std::size_t i = 0; i < w; ++i) out[i] = value(0, i);
        return out;
    }
    if (t >= c.times.back()) {
        for (std::size_t i = 0; i < w; ++i) out[i] = value(n - 1, i);
        return out;
    }
    const std::size_t k1 = static_cast<std::size_t>(std::upper_bound(c.times.begin(), c.times.end(), t) - c.times.begin());
    const std::size_t k0 = k1 - 1;
    const float span = c.times[k1] - c.times[k0];
    const float u = span > 0.0f ? (t - c.times[k0]) / span : 0.0f;
    if (c.interpolation == cgltf_interpolation_type_step) {
        for (std::size_t i = 0; i < w; ++i) out[i] = value(k0, i);
        return out;
    }
    if (cubic) {
        const float u2 = u * u, u3 = u2 * u;
        for (std::size_t i = 0; i < w; ++i) {
            const float p0 = value(k0, i), p1 = value(k1, i);
            const float m0 = c.values[(k0 * 3 + 2) * w + i] * span, m1 = c.values[(k1 * 3) * w + i] * span;
            out[i] = (2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * m1;
        }
        return out;
    }
    if (w == 4) { // rotations: the shorter way round
        glm::quat a(value(k0, 3), value(k0, 0), value(k0, 1), value(k0, 2));
        glm::quat b(value(k1, 3), value(k1, 0), value(k1, 1), value(k1, 2));
        const glm::quat q = glm::slerp(glm::normalize(a), glm::normalize(b), u);
        return {q.x, q.y, q.z, q.w};
    }
    for (std::size_t i = 0; i < w; ++i) out[i] = value(k0, i) + (value(k1, i) - value(k0, i)) * u;
    return out;
}

} // namespace

bool pack_clip_code_name(std::string_view name) {
    auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (name.size() < 3 || !upper(name[0]) || !digit(name[1]) || !digit(name[2])) return false;
    std::size_t i = 3;
    if (i < name.size() && upper(name[i])) ++i;
    if (i == name.size()) return true;
    if (name[i] != '_' || i + 1 == name.size()) return false;
    for (++i; i < name.size(); ++i)
        if (!std::isalnum(static_cast<unsigned char>(name[i]))) return false;
    return true;
}

PackClips read_pack_clips(std::span<const std::byte> glb, const CharacterModel& model,
                          const std::function<bool(std::string_view)>& wanted, std::string_view file_code) {
    PackClips out;
    auto refuse = [&](std::string why) {
        out.clips.clear();
        out.refused = true;
        out.log.push_back(std::move(why));
        return std::move(out);
    };
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, glb.data(), glb.size(), &raw) != cgltf_result_success) return refuse("not a glTF file");
    std::unique_ptr<cgltf_data, CgltfFree> data(raw);
    if (cgltf_load_buffers(&options, data.get(), nullptr) != cgltf_result_success ||
        cgltf_validate(data.get()) != cgltf_result_success)
        return refuse("the glTF file's buffers do not load");

    const std::size_t bones = model.bone_names.size();
    const std::size_t nodes = data->nodes_count;
    // Joints: nodes named as a bone, exactly or without "_TRACK".
    std::vector<int> bone_of(nodes, -1);
    std::vector<int> node_of(bones, -1);
    for (std::size_t n = 0; n < nodes; ++n) {
        const char* nm = data->nodes[n].name;
        if (!nm) continue;
        std::string_view name(nm);
        // A donor's file names its joints by the donor's code (ELMPEBIP01_TRACK for the Dark Elf's DAMPEBIP01_TRACK).
        std::string renamed;
        if (!file_code.empty() && file_code != model.code && name.starts_with(file_code)) {
            renamed = model.code + std::string(name.substr(file_code.size()));
            name = renamed;
        }
        for (std::size_t b = 0; b < bones; ++b) {
            const std::string& bn = model.bone_names[b];
            const bool short_form = bn.size() > 6 && bn.ends_with("_TRACK") && name == std::string_view(bn).substr(0, bn.size() - 6);
            if ((name == bn || short_form) && node_of[b] < 0) {
                bone_of[n] = static_cast<int>(b);
                node_of[b] = static_cast<int>(n);
                break;
            }
        }
    }
    // Every bone, or the file is another skeleton's: a classic model that borrows the wood elf's clips meets the
    // Luclin ELM.glb, renamed into a few of its bone names, and a partial match played a broken body.
    if (std::any_of(node_of.begin(), node_of.end(), [](int n) { return n < 0; })) {
        out.clips.clear();
        out.refused = true;
        out.other_skeleton = true;
        return out;
    }

    // The file's rest pose in its model space: the skin's bind pose, else the nodes' own transforms.
    std::vector<NodePose> rest_pose(nodes);
    for (std::size_t n = 0; n < nodes; ++n) rest_pose[n] = node_rest(data->nodes[n]);
    auto parent_of = [&](std::size_t n) -> int {
        const cgltf_node* p = data->nodes[n].parent;
        return p ? static_cast<int>(p - data->nodes) : -1;
    };
    auto world_of = [&](const std::vector<glm::mat4>& local) {
        std::vector<glm::mat4> world(nodes);
        std::vector<char> done(nodes, 0);
        std::function<const glm::mat4&(std::size_t)> get = [&](std::size_t n) -> const glm::mat4& {
            if (!done[n]) {
                const int p = parent_of(n);
                world[n] = p >= 0 ? get(static_cast<std::size_t>(p)) * local[n] : local[n];
                done[n] = 1;
            }
            return world[n];
        };
        for (std::size_t n = 0; n < nodes; ++n) get(n);
        return world;
    };
    std::vector<glm::mat4> rest_local(nodes);
    for (std::size_t n = 0; n < nodes; ++n) rest_local[n] = trs(rest_pose[n].t, rest_pose[n].r, rest_pose[n].s);
    std::vector<glm::mat4> file_rest = world_of(rest_local);
    if (data->skins_count > 0 && data->skins[0].inverse_bind_matrices) {
        const cgltf_skin& skin = data->skins[0];
        for (cgltf_size j = 0; j < skin.joints_count; ++j) {
            float m[16];
            if (!cgltf_accessor_read_float(skin.inverse_bind_matrices, j, m, 16)) continue;
            const glm::mat4 bind = glm::inverse(glm::make_mat4(m));
            if (finite(bind)) file_rest[static_cast<std::size_t>(skin.joints[j] - data->nodes)] = bind;
        }
    }
    for (const auto& m : file_rest)
        if (!finite(m)) return refuse("the file's rest pose is not finite");

    // The model's rest pose: the "" clip's first frame.
    std::vector<BonePose> eq_rest(bones);
    if (const auto it = model.clips.find(""); it != model.clips.end())
        for (std::size_t b = 0; b < bones && b < it->second.tracks.size(); ++b)
            if (!it->second.tracks[b].empty()) eq_rest[b] = it->second.tracks[b].front();
    std::vector<glm::mat4> eq_rest_model;
    model.compose(eq_rest, eq_rest_model);
    eq_rest_model.resize(bones, glm::mat4(1.0f));

    // The fixed offset per joint, from the file's rest to the model's, in model space.
    std::vector<glm::quat> offset(bones, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    for (std::size_t b = 0; b < bones; ++b)
        if (node_of[b] >= 0)
            offset[b] = glm::normalize(glm::inverse(rotation_of(kFromGltf * glm::mat3(file_rest[static_cast<std::size_t>(node_of[b])]))) *
                                       rotation_of(glm::mat3(eq_rest_model[b])));

    // The bones that move in model space: each root and its hip (the root's child with the most bones under it).
    std::vector<char> moves(bones, 0);
    {
        std::vector<int> below(bones, 0);
        for (auto it = model.order.rbegin(); it != model.order.rend(); ++it) {
            const int p = model.parents[*it];
            if (p >= 0) below[static_cast<std::size_t>(p)] += below[*it] + 1;
        }
        for (std::size_t b = 0; b < bones; ++b) {
            if (model.parents[b] >= 0) continue;
            moves[b] = 1;
            int hip = -1;
            for (std::size_t c = 0; c < bones; ++c)
                if (model.parents[c] == static_cast<int>(b) && (hip < 0 || below[c] > below[static_cast<std::size_t>(hip)]))
                    hip = static_cast<int>(c);
            if (hip >= 0) moves[static_cast<std::size_t>(hip)] = 1;
        }
    }

    std::set<std::string> unknown_joints;
    // A clip the manifest does not name (an alternative left out of its picks, say): skipped, and listed in one
    // debug line (--verbose), not a line each in the normal log.
    std::vector<std::string> unnamed;
    bool logged_scale = false;
    for (cgltf_size a = 0; a < data->animations_count; ++a) {
        const cgltf_animation& anim = data->animations[a];
        std::string name = anim.name ? anim.name : "";
        if (const auto bar = name.rfind('|'); bar != std::string::npos) name = name.substr(bar + 1);
        if (!pack_clip_code_name(name) && !(wanted && wanted(name))) {
            unnamed.push_back(std::move(name));
            continue;
        }
        // Each node's rotation and translation channels.
        std::vector<Channel> rot(nodes), tra(nodes);
        std::vector<char> has_rot(nodes, 0), has_tra(nodes, 0);
        bool bad = false;
        for (cgltf_size c = 0; c < anim.channels_count && !bad; ++c) {
            const cgltf_animation_channel& ch = anim.channels[c];
            if (!ch.target_node || !ch.sampler) continue;
            const std::size_t n = static_cast<std::size_t>(ch.target_node - data->nodes);
            if (bone_of[n] < 0) {
                if (ch.target_node->name) unknown_joints.insert(ch.target_node->name);
                continue;
            }
            if (ch.target_path == cgltf_animation_path_type_rotation) {
                bad = !read_channel(*ch.sampler, 4, rot[n]);
                has_rot[n] = 1;
            } else if (ch.target_path == cgltf_animation_path_type_translation) {
                bad = !read_channel(*ch.sampler, 3, tra[n]);
                has_tra[n] = 1;
            } else if (ch.target_path == cgltf_animation_path_type_scale && !logged_scale) {
                out.log.push_back("scale channels are ignored: a pack moves bones, it does not resize them");
                logged_scale = true;
            }
        }
        if (bad) {
            out.log.push_back("animation \"" + name + "\" skipped: a channel is unreadable or not finite");
            continue;
        }
        // The grid: the smallest key interval in whole ms (at least 1); one key everywhere is a 100 ms pose.
        float end = 0.0f, step = std::numeric_limits<float>::max();
        for (std::size_t n = 0; n < nodes; ++n)
            for (const Channel* ch : {&rot[n], &tra[n]}) {
                for (std::size_t k = 0; k < ch->times.size(); ++k) {
                    end = std::max(end, ch->times[k]);
                    if (k && ch->times[k] > ch->times[k - 1]) step = std::min(step, ch->times[k] - ch->times[k - 1]);
                }
            }
        AnimationClip clip;
        if (step == std::numeric_limits<float>::max()) {
            clip.frame_ms = 100;
            clip.frame_count = 1;
        } else {
            clip.frame_ms = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(step * 1000.0f)));
            clip.frame_count = static_cast<std::uint32_t>(std::lround(end * 1000.0f / static_cast<float>(clip.frame_ms))) + 1;
        }
        std::vector<std::vector<BonePose>> keys(bones, std::vector<BonePose>(clip.frame_count));
        std::vector<glm::mat4> local(nodes);
        std::vector<glm::mat4> full(bones);
        std::vector<glm::quat> model_rot(bones);
        for (std::uint32_t f = 0; f < clip.frame_count && !bad; ++f) {
            const float t = std::min(end, static_cast<float>(f * clip.frame_ms) / 1000.0f);
            for (std::size_t n = 0; n < nodes; ++n) {
                NodePose p = rest_pose[n];
                if (has_rot[n]) {
                    const auto v = sample(rot[n], t);
                    p.r = glm::normalize(glm::quat(v[3], v[0], v[1], v[2]));
                }
                if (has_tra[n]) {
                    const auto v = sample(tra[n], t);
                    p.t = glm::vec3(v[0], v[1], v[2]);
                }
                local[n] = trs(p.t, p.r, p.s);
            }
            const std::vector<glm::mat4> world = world_of(local);
            for (const std::uint32_t b : model.order) {
                const int parent = model.parents[b];
                const int n = node_of[b];
                BonePose pose = eq_rest[b];
                const glm::quat parent_rot = parent >= 0 ? model_rot[static_cast<std::size_t>(parent)] : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                if (n >= 0) {
                    const glm::quat wanted_rot = glm::normalize(rotation_of(kFromGltf * glm::mat3(world[static_cast<std::size_t>(n)])) * offset[b]);
                    pose.rotation = glm::normalize(glm::inverse(parent_rot) * wanted_rot);
                    if (moves[b]) {
                        const glm::vec3 moved = kFromGltf * (glm::vec3(world[static_cast<std::size_t>(n)][3]) -
                                                             glm::vec3(file_rest[static_cast<std::size_t>(n)][3]));
                        const glm::vec3 at = glm::vec3(eq_rest_model[b][3]) + moved;
                        const glm::mat4 parent_full = parent >= 0 ? full[static_cast<std::size_t>(parent)] : glm::mat4(1.0f);
                        pose.translation = glm::vec3(glm::inverse(parent_full) * glm::vec4(at, 1.0f));
                    }
                }
                model_rot[b] = glm::normalize(parent_rot * pose.rotation);
                const glm::mat4 parent_full = parent >= 0 ? full[static_cast<std::size_t>(parent)] : glm::mat4(1.0f);
                full[b] = parent_full * trs(pose.translation, pose.rotation, pose.scale);
                if (!finite(full[b])) bad = true;
                keys[b][f] = pose;
            }
        }
        if (bad) {
            out.log.push_back("animation \"" + name + "\" skipped: its poses are not finite");
            continue;
        }
        clip.tracks.reserve(bones);
        for (auto& k : keys) clip.tracks.emplace_back(BoneFrames(std::move(k)));
        out.clips[name] = std::move(clip);
    }
    if (!unnamed.empty()) {
        std::string line = std::to_string(unnamed.size()) +
                           (unnamed.size() == 1 ? " animation" : " animations") +
                           " skipped, neither a clip code nor named by the manifest:";
        for (std::size_t i = 0; i < unnamed.size(); ++i) line += (i == 0 ? " \"" : ", \"") + unnamed[i] + "\"";
        out.debug_log.push_back(std::move(line));
    }
    for (const auto& j : unknown_joints) out.log.push_back("joint \"" + j + "\" is not one of the model's bones: ignored");
    return out;
}

std::vector<std::filesystem::path> animation_pack_setting(std::string_view value, const std::filesystem::path& packs) {
    std::vector<std::filesystem::path> out;
    auto trim = [](std::string_view v) {
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
        return v;
    };
    while (!value.empty()) {
        const std::size_t comma = value.find(',');
        const std::string_view item = trim(value.substr(0, comma));
        value = comma == std::string_view::npos ? std::string_view{} : value.substr(comma + 1);
        if (item.empty()) continue;
        std::string low(item);
        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (low == "off") return {};
        const std::filesystem::path p(std::u8string(item.begin(), item.end()));
        out.push_back(p.is_absolute() ? p : packs / p);
    }
    return out;
}

std::vector<std::string> animation_pack_names(const std::filesystem::path& packs) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(packs, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) out.push_back(path_utf8(it->path().filename()));
    std::sort(out.begin(), out.end());
    return out;
}

int animation_pack_choice(std::string_view value, const std::vector<std::string>& names) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    std::string low(value);
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (low.empty() || low == "off") return 0;
    for (std::size_t i = 0; i < names.size(); ++i)
        if (names[i] == value) return static_cast<int>(i + 1);
    return -1; // several packs, a path, or a folder no longer there
}

std::optional<std::string> animation_pack_value(int choice, const std::vector<std::string>& names) {
    if (choice < 0 || choice > static_cast<int>(names.size())) return std::nullopt;
    if (choice == 0) return std::string("off");
    return names[static_cast<std::size_t>(choice - 1)];
}

PackManifest parse_pack_manifest(std::string_view text) {
    PackManifest out;
    std::string section, clip_section, set_section;
    auto trim = [](std::string_view v) {
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
        while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
        return v;
    };
    auto lower = [](std::string_view v) {
        std::string l(v);
        for (char& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return l;
    };
    auto style_bit = [](const std::string& name) -> std::uint8_t {
        if (name == "none") return kPackStyleNone;
        if (name == "1h") return kPackStyle1H;
        if (name == "2h" || name == "2s" || name == "2b" || name == "2p") return kPackStyle2H;
        if (name == "dw") return kPackStyleDW;
        if (name == "sh") return kPackStyleSH;
        return 0;
    };
    int line_no = 0;
    while (!text.empty()) {
        ++line_no;
        const std::size_t nl = text.find('\n');
        std::string_view line = trim(text.substr(0, nl));
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
        if (line.empty() || line.front() == '#' || line.front() == ';') continue;
        // A comment after a line's content (`-> game:L01   ## a note`): a `#` after a space or tab ends the line,
        // as no animation name or condition holds one. Kept, it was read as part of the clip's name.
        for (std::size_t k = 1; k < line.size(); ++k)
            if (line[k] == '#' && (line[k - 1] == ' ' || line[k - 1] == '\t')) {
                line = trim(line.substr(0, k));
                break;
            }
        if (line.front() == '[') {
            const std::size_t close = line.find(']');
            section = close == std::string_view::npos ? std::string() : std::string(trim(line.substr(1, close - 1)));
            clip_section = starts_with_any_case(section, kClipSection)
                               ? std::string(trim(std::string_view(section).substr(kClipSection.size())))
                               : std::string();
            set_section = starts_with_any_case(section, kSetSection)
                              ? std::string(trim(std::string_view(section).substr(kSetSection.size())))
                              : std::string();
            for (char& c : section) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            continue;
        }
        if (starts_with_any_case(section, kClipSection)) {
            // [clip <name>]: the settings of one animation (the section name keeps its case: names are exact).
            const std::size_t eq = line.find('=');
            if (eq == std::string_view::npos) continue;
            const std::string key = lower(trim(line.substr(0, eq)));
            const std::string_view value = trim(line.substr(eq + 1));
            PackClipSettings& set = out.clip_settings[clip_section];
            if (key == "loop") {
                const std::string v = lower(value);
                if (v == "yes" || v == "no") set.loop = v == "yes";
            } else if (key == "speed") {
                float f = 0.0f;
                const auto r = float_from_chars(value.data(), value.data() + value.size(), f);
                if (r.ec == std::errc() && std::isfinite(f) && f > 0.0f) set.speed = f;
            }
            continue;
        }
        if (!set_section.empty()) {
            // [set <name>]: single, combo, combo_every (combo_play is `run`; reset_ms is not read yet).
            const std::size_t eq = line.find('=');
            if (eq == std::string_view::npos) continue;
            const std::string key = lower(trim(line.substr(0, eq)));
            std::string_view value = trim(line.substr(eq + 1));
            PackSet& set = out.sets[set_section];
            auto words = [&](std::string_view v) {
                std::vector<std::string> names;
                while (!v.empty()) {
                    const std::size_t comma = v.find(',');
                    if (const std::string_view n = trim(v.substr(0, comma)); !n.empty())
                        names.push_back(pack_animation_name(n));
                    v = comma == std::string_view::npos ? std::string_view{} : v.substr(comma + 1);
                }
                return names;
            };
            auto mode = [&](std::string_view& v) {
                const std::string first = lower(v.substr(0, v.find_first_of(" \t")));
                if (first == "pick" || first == "sequence") {
                    v = trim(v.substr(first.size()));
                    return first == "pick" ? PackSet::Mode::Pick : PackSet::Mode::Sequence;
                }
                return PackSet::Mode::One;
            };
            if (key == "single") {
                set.single_mode = mode(value);
                set.single = words(value);
            } else if (key == "combo") {
                set.combo_pick = mode(value) == PackSet::Mode::Pick;
                set.combo = words(value);
            } else if (key == "combo_every") {
                const std::size_t dash = value.find('-');
                auto number = [](std::string_view v) {
                    std::uint32_t n = 0;
                    for (char c : v)
                        if (c >= '0' && c <= '9') n = n * 10 + static_cast<std::uint32_t>(c - '0');
                    return n;
                };
                set.combo_every_min = number(value.substr(0, dash));
                set.combo_every_max = dash == std::string_view::npos ? set.combo_every_min : number(value.substr(dash + 1));
                if (set.combo_every_max < set.combo_every_min) set.combo_every_max = set.combo_every_min;
            }
            continue;
        }
        if (!pack_clip_code_name(section)) continue;
        const std::size_t arrow = line.find("->");
        if (arrow == std::string_view::npos) continue;
        std::string_view head = trim(line.substr(0, arrow));
        const std::string_view target = trim(line.substr(arrow + 2));
        if (target.empty()) continue;
        PackRule rule;
        const std::string first = lower(head.substr(0, head.find_first_of(" \t")));
        if (first == "when") {
            head.remove_prefix(4);
            rule.styles = 0;
            bool any_style = false, unread = false;
            while (!(head = trim(head)).empty()) {
                const std::size_t end = head.find_first_of(" \t");
                const std::string cond = lower(head.substr(0, end));
                head = end == std::string_view::npos ? std::string_view{} : head.substr(end);
                if (cond == "combat") {
                    rule.combat_only = true;
                } else if (cond.starts_with("class=")) {
                    static constexpr std::string_view kClasses[] = {"war", "clr", "pal", "rng", "shd", "dru",
                                                                    "mnk", "brd", "rog", "shm", "nec", "wiz",
                                                                    "mag", "enc", "bst", "ber"};
                    std::string_view list = std::string_view(cond).substr(6);
                    while (!list.empty()) {
                        const std::size_t comma = list.find(',');
                        const std::string_view name = trim(list.substr(0, comma));
                        for (std::size_t k = 0; k < std::size(kClasses); ++k)
                            if (name == kClasses[k]) rule.classes.push_back(static_cast<std::uint8_t>(k + 1));
                        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
                    }
                } else if (cond.starts_with("weapon=")) {
                    std::string_view list = std::string_view(cond).substr(7);
                    while (!list.empty()) {
                        const std::size_t comma = list.find(',');
                        const std::string_view name = trim(list.substr(0, comma));
                        static constexpr std::pair<std::string_view, std::uint8_t> kWeapons[] = {
                            {"1hs", kPackWeapon1HS}, {"2hs", kPackWeapon2HS}, {"1hp", kPackWeapon1HP},
                            {"1hb", kPackWeapon1HB}, {"2hb", kPackWeapon2HB}, {"2hp", kPackWeapon2HP}};
                        bool known = false;
                        for (const auto& [n, bit] : kWeapons)
                            if (name == n) {
                                rule.weapons |= bit;
                                known = true;
                            }
                        if (!known && !name.empty()) unread = true;
                        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
                    }
                    if (!rule.weapons) unread = true;
                } else if (cond.starts_with("style=")) {
                    any_style = true;
                    std::string_view list = std::string_view(cond).substr(6);
                    while (!list.empty()) {
                        const std::size_t comma = list.find(',');
                        rule.styles |= style_bit(std::string(trim(list.substr(0, comma))));
                        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
                    }
                } else {
                    unread = true;
                }
            }
            if (!any_style) rule.styles = kPackStyleAll;
            if (unread) {
                out.log.push_back("[" + section + "] line " + std::to_string(line_no) +
                                  ": a condition not read yet; the rule is skipped");
                continue;
            }
        } else if (first != "default") {
            continue;
        }
        if (starts_with_any_case(target, kPackSetPrefix)) {
            rule.clip = std::string(kPackSetPrefix) + std::string(trim(target.substr(kPackSetPrefix.size())));
        } else {
            rule.clip = pack_animation_name(target);
        }
        out.slots[section].push_back(std::move(rule));
    }
    return out;
}

void set_pack_weapons(PackState& state, std::uint8_t primary, std::uint8_t secondary) {
    state.weapons = 0;
    state.weapons_known = false;
    bool unknown = false;
    for (const std::uint8_t type : {primary, secondary}) {
        if (type == kPackHandNothing) continue;
        if (type == kPackHandUnknown) {
            unknown = true;
            continue;
        }
        switch (type) { // EQEmu ItemTypes
        case 0: state.weapons |= kPackWeapon1HS; break;
        case 1: state.weapons |= kPackWeapon2HS; break;
        case 2: state.weapons |= kPackWeapon1HP; break;
        case 3: state.weapons |= kPackWeapon1HB; break;
        case 4: state.weapons |= kPackWeapon2HB; break;
        case 35: state.weapons |= kPackWeapon2HP; break;
        default: state.weapons |= kPackWeaponOther; break;
        }
    }
    state.weapons_known = !unknown && state.weapons != 0;
}

namespace {
std::mutex g_packs_mutex;
std::vector<std::filesystem::path> g_packs;
std::vector<std::pair<std::filesystem::path, PackKey>> g_pack_keys;

// The pack's file for the model `file` (its code): <file>.glb, else the sealed <file>.hsglb; empty when neither. A
// plain file wins, so a creator can lay a .glb being worked on over an installed pack's sealed one.
std::filesystem::path pack_model_file(const std::filesystem::path& pack, const std::string& file) {
    std::error_code ec;
    std::filesystem::path glb = pack / (file + ".glb");
    if (std::filesystem::is_regular_file(glb, ec)) return glb;
    std::filesystem::path sealed = pack / (file + std::string(kSealedPackExtension));
    if (std::filesystem::is_regular_file(sealed, ec)) return sealed;
    return {};
}

// The .glb's bytes of pack_model_file's `path`: a sealed one opened with the pack's key. nullopt with *why.
std::optional<std::vector<std::byte>> read_pack_model_file(const std::filesystem::path& pack,
                                                           const std::filesystem::path& path, const std::string& file,
                                                           std::string* why) {
    auto bytes = read_file(path);
    if (!bytes) {
        *why = "cannot read";
        return std::nullopt;
    }
    if (path.extension() != kSealedPackExtension) return bytes;
    const auto key = animation_pack_key(pack);
    if (!key) {
        *why = "sealed, and the pack has no key (a sealed pack plays only as installed from Add-ons)";
        return std::nullopt;
    }
    auto open = open_pack_file(*bytes, *key, file, kMaxReadFileSize, why);
    if (!open) *why = "sealed, and it " + *why;
    return open;
}
} // namespace

void set_animation_packs(std::vector<std::filesystem::path> folders) {
    std::lock_guard lock(g_packs_mutex);
    g_packs = std::move(folders);
}

std::vector<std::filesystem::path> animation_packs() {
    std::lock_guard lock(g_packs_mutex);
    return g_packs;
}

namespace {
// A folder as keys are matched: normalised, without a trailing separator ("pack/." and "pack/" are "pack").
std::filesystem::path folder_key(const std::filesystem::path& folder) {
    std::filesystem::path n = folder.lexically_normal();
    if (!n.has_filename() && n.has_parent_path()) n = n.parent_path();
    return n;
}
} // namespace

void set_animation_pack_keys(std::vector<std::pair<std::filesystem::path, PackKey>> keys) {
    for (auto& [folder, key] : keys) folder = folder_key(folder);
    std::lock_guard lock(g_packs_mutex);
    g_pack_keys = std::move(keys);
}

std::optional<PackKey> animation_pack_key(const std::filesystem::path& folder) {
    const std::filesystem::path want = folder_key(folder);
    std::lock_guard lock(g_packs_mutex);
    for (const auto& [f, key] : g_pack_keys)
        if (f == want) return key;
    return std::nullopt;
}

namespace {
std::atomic<bool> g_packs_enabled{true};
} // namespace

void set_animation_packs_enabled(bool on) { g_packs_enabled.store(on, std::memory_order_relaxed); }

bool animation_packs_enabled() { return g_packs_enabled.load(std::memory_order_relaxed); }

std::optional<bool> debug_anipack_switch(std::string_view args, bool now) {
    std::string word;
    for (char ch : args)
        if (!std::isspace(static_cast<unsigned char>(ch)))
            word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    if (word.empty()) return !now;
    if (word == "enable" || word == "on") return true;
    if (word == "disable" || word == "off") return false;
    return std::nullopt;
}

std::size_t apply_animation_packs(CharacterModel& model) {
    const std::vector<std::filesystem::path> packs = animation_packs();
    if (packs.empty()) return 0;
    std::set<std::string, std::less<>> done; // clip codes a pack has already given
    // [clip game:<code>]: settings for the model's own clip where a rule names it `game:<code>`, the first pack's.
    std::map<std::string, PackClipSettings, std::less<>> game_settings;
    std::vector<std::string> files{model.code};
    if (!model.animation_donor.empty() && model.animation_donor != model.code) files.push_back(model.animation_donor);
    for (const auto& pack : packs) {
        for (const std::string& file : files) {
            const std::filesystem::path glb = pack_model_file(pack, file);
            if (glb.empty()) continue;
            PackManifest manifest;
            if (auto ini = read_file(pack / (file + ".ini"), std::uint64_t{1} << 20)) {
                manifest = parse_pack_manifest(
                    std::string_view(reinterpret_cast<const char*>(ini->data()), ini->size()));
            }
            std::set<std::string, std::less<>> named;
            for (const auto& [slot, rules] : manifest.slots)
                for (const PackRule& r : rules)
                    if (!r.clip.starts_with(kPackGamePrefix) && !r.clip.starts_with(kPackSetPrefix)) named.insert(r.clip);
            for (const auto& [set_name, set] : manifest.sets) {
                for (const auto& n : set.single)
                    if (!n.starts_with(kPackGamePrefix)) named.insert(n);
                for (const auto& n : set.combo)
                    if (!n.starts_with(kPackGamePrefix)) named.insert(n);
            }
            std::string why;
            const auto bytes = read_pack_model_file(pack, glb, file, &why);
            if (!bytes) {
                log::warn("animation pack {}: {}", path_utf8(glb), why);
                continue;
            }
            PackClips read =
                read_pack_clips(*bytes, model, [&](std::string_view n) { return named.contains(n); }, file);
            if (read.other_skeleton) continue; // a classic model meeting a Luclin file: not this model's, said nowhere
            for (const auto& line : manifest.log) log::info("animation pack {}: {}", path_utf8(pack / (file + ".ini")), line);
            for (const auto& line : read.log) log::info("animation pack {} for {}: {}", path_utf8(glb), model.code, line);
            for (const auto& line : read.debug_log)
                log::debug("animation pack {} for {}: {}", path_utf8(glb), model.code, line);
            if (read.refused) continue;
            std::size_t given = 0;
            // [clip game:<code>] (`game:` in any case): kept by the code in upper case, as rules name it.
            for (const auto& [name, set] : manifest.clip_settings) {
                const std::string_view n = name;
                if (n.size() <= kPackGamePrefix.size() || !starts_with_any_case(n, kPackGamePrefix)) continue;
                game_settings.try_emplace(upper_ascii(n.substr(kPackGamePrefix.size())), set);
            }
            // The manifest's slots: their rules, chosen as the slot plays (CharacterModel::clip with a PackState),
            // and the animations they name, kept under their names.
            for (const auto& [set_name, set] : manifest.sets) model.pack_sets.try_emplace(set_name, set);
            for (const auto& [slot, rules] : manifest.slots) {
                if (done.contains(slot)) continue;
                model.pack_rules[slot] = rules;
                done.insert(slot);
                ++given;
            }
            auto direct_code = [](std::string_view name) {
                return pack_clip_code_name(name) && name.find('_') == std::string_view::npos;
            };
            for (const auto& [name, clip] : read.clips) {
                if (!named.contains(name)) continue;
                const auto [it, added] = model.clips.try_emplace(name, clip);
                if (!added) continue;
                // A rule or set can name a direct replacement too. Remember the missing original
                // before give() sees the newly inserted clip as part of the model.
                if (direct_code(name)) model.pack_originals.try_emplace(name, std::nullopt);
                it->second.from_pack = true;
                if (const auto set = manifest.clip_settings.find(name); set != manifest.clip_settings.end()) {
                    it->second.pack_loop = set->second.loop;
                    it->second.pack_speed = set->second.speed;
                }
            }
            // Animations named by a clip code replace the model's clip of that code, and its held take (P01 for
            // P01B: a Luclin model holding anything plays its B tracks, CharacterModel::held_aliases) unless the
            // pack gives that take itself.
            // A clip code's own [clip <code>] settings go with it, and with the held take it covers.
            std::vector<std::tuple<std::string, const AnimationClip*, std::string>> takes;
            auto give = [&](const std::string& code, const AnimationClip& clip, const std::string& settings_name) {
                if (done.contains(code)) return;
                // the model's own, for when the packs are switched off (/debug_anipack); none when it had none
                if (!model.pack_originals.contains(code)) {
                    const auto own = model.clips.find(code);
                    model.pack_originals.emplace(
                        code, own != model.clips.end() ? std::optional<AnimationClip>(own->second) : std::nullopt);
                }
                AnimationClip& given_clip = model.clips[code];
                given_clip = clip;
                given_clip.from_pack = true;
                if (const auto set = manifest.clip_settings.find(settings_name); set != manifest.clip_settings.end()) {
                    given_clip.pack_loop = set->second.loop;
                    given_clip.pack_speed = set->second.speed;
                }
                done.insert(code);
                ++given;
                if (const auto held = model.held_aliases.find(code); held != model.held_aliases.end())
                    takes.emplace_back(held->second, &clip, settings_name);
            };
            for (const auto& [name, clip] : read.clips)
                if (direct_code(name)) give(name, clip, name);
            for (const auto& [take, clip, settings_name] : takes)
                if (!read.clips.contains(take) && !manifest.slots.contains(take)) give(take, *clip, settings_name);
            log::info("animation pack {}: {} clips for {}", path_utf8(glb), given, model.code);
        }
    }
    // A game clip a pack gives settings: a copy of what `game:<code>` plays (its tracks shared, not copied), under
    // "game:<code>", and of its held take under "game:<take>", so the model's own clip, played where no rule names
    // it, keeps the game's rate (CharacterModel::clip with a PackState). The model's own clip, not one a pack gave
    // the same code (CharacterModel::own_clip).
    for (const auto& [code, set] : game_settings) {
        const AnimationClip* own = model.own_clip(code, false);
        if (!own) {
            log::info("animation packs: [clip game:{}] for {}, which has no {}", code, model.code, code);
            continue;
        }
        auto copy = [&](const std::string& name, const AnimationClip& from) {
            AnimationClip c = from;
            c.from_pack = true;
            c.pack_game = true;
            c.pack_loop = set.loop;
            c.pack_speed = set.speed;
            model.clips.insert_or_assign(std::string(kPackGamePrefix) + name, std::move(c));
        };
        if (const auto held = model.held_aliases.find(code); held != model.held_aliases.end())
            if (const AnimationClip* take = model.own_clip(code, true); take && take != own) copy(held->second, *take);
        copy(code, *own);
    }
    return done.size();
}

std::vector<std::string> pack_animation_names(std::span<const std::byte> glb) {
    std::vector<std::string> out;
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    if (cgltf_parse(&options, glb.data(), glb.size(), &raw) != cgltf_result_success) return out;
    std::unique_ptr<cgltf_data, CgltfFree> data(raw);
    for (cgltf_size i = 0; i < data->animations_count; ++i) {
        std::string name = data->animations[i].name ? data->animations[i].name : "";
        if (const auto bar = name.rfind('|'); bar != std::string::npos) name = name.substr(bar + 1);
        if (!name.empty()) out.push_back(std::move(name));
    }
    return out;
}

PackAnimationLookup read_pack_animation(const CharacterModel& model, std::string_view name) {
    constexpr std::size_t kNear = 8;
    auto low = [](std::string_view v) {
        std::string l(v);
        for (char& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return l;
    };
    const std::string want = low(name);
    PackAnimationLookup out;
    std::vector<std::string> files{model.code};
    if (!model.animation_donor.empty() && model.animation_donor != model.code) files.push_back(model.animation_donor);
    for (const auto& pack : animation_packs()) {
        for (const std::string& file : files) {
            const std::filesystem::path glb = pack_model_file(pack, file);
            if (glb.empty()) continue;
            std::string why;
            const auto bytes = read_pack_model_file(pack, glb, file, &why);
            if (!bytes) continue;
            ++out.files;
            // The whole name first; else the one name ending in "_<name>" (the slot code left off).
            std::string chosen;
            std::vector<std::string> ends;
            for (const std::string& n : pack_animation_names(*bytes)) {
                const std::string l = low(n);
                if (l == want) {
                    chosen = n;
                    break;
                }
                if (l.size() > want.size() && l.ends_with(want) && l[l.size() - want.size() - 1] == '_')
                    ends.push_back(n);
                else if (!want.empty() && l.find(want) != std::string::npos && out.near.size() < kNear &&
                         std::find(out.near.begin(), out.near.end(), n) == out.near.end())
                    out.near.push_back(n);
            }
            if (chosen.empty() && ends.size() == 1) chosen = ends.front();
            if (chosen.empty()) {
                for (const auto& n : ends)
                    if (out.near.size() < kNear) out.near.insert(out.near.begin(), n);
                continue;
            }
            PackClips read =
                read_pack_clips(*bytes, model, [&](std::string_view n) { return n == chosen; }, file);
            if (read.refused) continue;
            const auto it = read.clips.find(chosen);
            if (it == read.clips.end()) continue;
            PackAnimation found{std::move(it->second), chosen, glb};
            found.clip.from_pack = true;
            if (auto ini = read_file(pack / (file + ".ini"), std::uint64_t{1} << 20)) {
                const PackManifest manifest =
                    parse_pack_manifest(std::string_view(reinterpret_cast<const char*>(ini->data()), ini->size()));
                if (const auto set = manifest.clip_settings.find(found.name); set != manifest.clip_settings.end()) {
                    found.clip.pack_loop = set->second.loop;
                    found.clip.pack_speed = set->second.speed;
                }
            }
            out.found = std::move(found);
            out.near.clear();
            return out;
        }
    }
    return out;
}

std::vector<PackAnimationList> list_pack_animations(const CharacterModel& model, std::string_view filter) {
    auto low = [](std::string_view v) {
        std::string l(v);
        for (char& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return l;
    };
    const std::string want = low(filter);
    std::vector<PackAnimationList> out;
    std::vector<std::string> files{model.code};
    if (!model.animation_donor.empty() && model.animation_donor != model.code) files.push_back(model.animation_donor);
    for (const auto& pack : animation_packs()) {
        for (const std::string& file : files) {
            const std::filesystem::path glb = pack_model_file(pack, file);
            if (glb.empty()) continue;
            std::string why;
            const auto bytes = read_pack_model_file(pack, glb, file, &why);
            if (!bytes) continue;
            PackAnimationList list{glb, {}};
            for (auto& n : pack_animation_names(*bytes))
                if (want.empty() || low(n).find(want) != std::string::npos) list.names.push_back(std::move(n));
            out.push_back(std::move(list));
        }
    }
    return out;
}

CharacterModel pack_skeleton(const CharacterModel& model) {
    CharacterModel out;
    out.code = model.code;
    out.animation_donor = model.animation_donor;
    out.bone_names = model.bone_names;
    out.parents = model.parents;
    out.order = model.order;
    out.inverse_bind = model.inverse_bind;
    if (const auto rest = model.clips.find(""); rest != model.clips.end()) out.clips.emplace("", rest->second);
    return out;
}

std::size_t reapply_animation_packs(CharacterModel& model) {
    for (auto& [code, own] : model.pack_originals) {
        if (own) model.clips[code] = std::move(*own);
        else model.clips.erase(code);
    }
    std::erase_if(model.clips, [](const auto& kv) { return kv.second.from_pack; });
    model.pack_rules.clear();
    model.pack_sets.clear();
    model.pack_originals.clear();
    return apply_animation_packs(model);
}

void merge_pack_reload(CharacterModel& target, CharacterModel&& fresh) {
    for (auto& [name, clip] : fresh.clips) {
        const auto it = target.clips.find(name);
        if (it == target.clips.end()) {
            target.clips.emplace(name, std::move(clip));
        } else if (clip.from_pack || it->second.from_pack) {
            it->second = std::move(clip); // a pack's clip, or the model's own back where a pack's was
        }
    }
    target.pack_rules = std::move(fresh.pack_rules);
    target.pack_sets = std::move(fresh.pack_sets);
    target.pack_originals = std::move(fresh.pack_originals);
    ++target.clip_revision;
}

namespace {
struct NotedModel {
    std::weak_ptr<const CharacterModel> model;
    std::weak_ptr<std::recursive_mutex> mutex;
};
std::mutex g_noted_mutex;
std::vector<NotedModel> g_noted;

struct ReloadedModel {
    std::shared_ptr<const CharacterModel> target;
    std::shared_ptr<std::recursive_mutex> mutex;
    CharacterModel fresh;
    std::size_t clips = 0;
};
// The reload running, if any (the frame's thread alone touches it).
std::future<std::vector<ReloadedModel>> g_reload;

// Whether a pack has a file for `model` (its own or its donor's), or the packs gave it something before.
bool reload_reaches(const CharacterModel& model, const std::vector<std::filesystem::path>& packs) {
    if (!model.pack_rules.empty() || !model.pack_originals.empty()) return true;
    if (std::any_of(model.clips.begin(), model.clips.end(), [](const auto& kv) { return kv.second.from_pack; }))
        return true;
    for (const auto& pack : packs) {
        if (!pack_model_file(pack, model.code).empty()) return true;
        if (!model.animation_donor.empty() && !pack_model_file(pack, model.animation_donor).empty()) return true;
    }
    return false;
}
} // namespace

void note_pack_model(const std::shared_ptr<const CharacterModel>& model, std::shared_ptr<std::recursive_mutex> mutex) {
    if (!model) return;
    std::lock_guard lock(g_noted_mutex);
    std::erase_if(g_noted, [](const NotedModel& n) { return n.model.expired(); });
    g_noted.push_back({model, mutex});
}

bool start_animation_pack_reload() {
    if (g_reload.valid()) return false;
    std::vector<std::pair<std::shared_ptr<const CharacterModel>, std::shared_ptr<std::recursive_mutex>>> models;
    {
        std::lock_guard lock(g_noted_mutex);
        std::erase_if(g_noted, [](const NotedModel& n) { return n.model.expired(); });
        for (const auto& n : g_noted)
            if (auto m = n.model.lock()) models.emplace_back(std::move(m), n.mutex.lock());
    }
    g_reload = core::file_writer().read([models = std::move(models)] {
        const auto packs = animation_packs();
        std::vector<ReloadedModel> out;
        for (const auto& [model, mutex] : models) {
            if (!mutex || !reload_reaches(*model, packs)) continue;
            ReloadedModel r{model, mutex, {}, 0};
            {
                // The copy under the model's library lock, as its dressing reads it; the files outside it.
                std::lock_guard lock(*mutex);
                r.fresh = *model;
            }
            r.clips = reapply_animation_packs(r.fresh);
            out.push_back(std::move(r));
        }
        return out;
    });
    return true;
}

std::optional<PackReloadResult> finish_animation_pack_reload(bool wait) {
    if (!g_reload.valid()) return std::nullopt;
    if (!wait && g_reload.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
    std::vector<ReloadedModel> done = g_reload.get();
    PackReloadResult result;
    for (auto& r : done) {
        // The only change to a built model: the frame's thread, between frames, with the library's dressing held off.
        std::lock_guard lock(*r.mutex);
        merge_pack_reload(const_cast<CharacterModel&>(*r.target), std::move(r.fresh));
        ++result.models;
        result.clips += r.clips;
    }
    log::info("animation packs: read again for {} models, {} clips", result.models, result.clips);
    return result;
}

} // namespace hailstone::assets
