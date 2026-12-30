#include "app/addon_manager.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <set>
#include <system_error>
#include <utility>

#include "app/addon_cfg.h"
#include "app/addon_fetch.h"
#include "app/update_install.h"
#include "core/addon_source.h"
#include "core/ascii_case.h"
#include "core/atomic_file.h"
#include "core/binary_header.h"
#include "core/config.h"
#include "core/log.h"
#include "core/path_utf8.h"
#include "core/version.h"
#include "net/server_files.h"
#include "plugin/native_plugins.h"
#include "plugin/policy.h"
#include "platform/crash_log.h"
#include "platform/thread_name.h"

namespace hailstone::app {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool iequal(std::string_view a, std::string_view b) { return lower(a) == lower(b); }

bool newer(const Version& a, const std::string& b) {
    auto v = parse_version(b);
    return !v || compare_versions(a, *v) > 0;
}

// Whether two source texts name the same repository (whatever tag or branch).
bool same_repository(std::string_view a, std::string_view b) {
    auto x = parse_addon_link(a), y = parse_addon_link(b);
    return x && y && iequal(x->owner, y->owner) && iequal(x->repo, y->repo);
}

// Whether two source texts are the same source, tag or branch included.
bool same_source(std::string_view a, std::string_view b) {
    auto x = parse_addon_link(a), y = parse_addon_link(b);
    return x && y && iequal(x->owner, y->owner) && iequal(x->repo, y->repo) && x->tag == y->tag &&
           x->branch == y->branch;
}

// installed.txt's auto-update switch for an add-on as it is now (false: not installed).
bool auto_update_on(const fs::path& data_dir, std::string_view name) {
    const auto all = read_installed_addons(data_dir);
    const InstalledAddon* a = find_addon(all, name);
    return a && a->auto_update;
}

std::string joined(const std::vector<std::string>& words) {
    std::string out;
    for (const auto& w : words) out += (out.empty() ? "" : ",") + w;
    return out;
}

fs::path rel(std::string_view name) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()), name.size()));
}

} // namespace

AddonSettings addon_settings(const Config& config) {
    AddonSettings s;
    s.check = config.get_bool("addons.check", true);
    s.check_hours = std::max(0, config.get_int("addons.check_hours", 6));
    s.allow_unsigned = config.get_bool("addons.allow_unsigned", true);
    return s;
}

std::string_view addon_state_word(AddonState state) {
    switch (state) {
    case AddonState::Idle: return "idle";
    case AddonState::Checking: return "checking";
    case AddonState::UpToDate: return "uptodate";
    case AddonState::Available: return "available";
    case AddonState::Downloading: return "downloading";
    case AddonState::Ready: return "ready";
    case AddonState::NeedsApproval: return "approval";
    case AddonState::Modified: return "modified";
    case AddonState::RemovalRequested: return "removal";
    case AddonState::Blocked: return "blocked";
    case AddonState::Failed: return "failed";
    }
    return "idle";
}

AddonManager::AddonManager(AddonsEnv env) : env_(std::move(env)) {
    if (!env_.now)
        env_.now = [] {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        };
    {
        // The list at once (the hashes, which read every file, come from the worker).
        Changing lock(*this);
        for (auto& a : read_installed_addons(env_.data_dir)) {
            AddonStatus s;
            s.addon = std::move(a);
            status_.addons.push_back(std::move(s));
        }
    }
    worker_ = std::thread([this] { run(); });
    post([this] { reload_rows(); });
}

AddonManager::~AddonManager() {
    // An install or a removal under way is finished, not cut off (the journal would undo it at the next start).
    wait_moves();
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    cancel_ = true;
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void AddonManager::post(std::function<void()> job) {
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    cv_.notify_all();
}

void AddonManager::run() {
    platform::name_thread("add-ons");
    platform::CrashStack crash_stack;
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            running_job_ = true;
        }
        job();
        {
            std::lock_guard lock(mutex_);
            running_job_ = false;
        }
        cv_.notify_all();
    }
}

void AddonManager::wait_idle() {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [this] { return stop_ || (jobs_.empty() && !running_job_); });
}

void AddonManager::say(std::string text, bool error) {
    if (error) log::warn("Add-ons: {}", text);
    else log::info("Add-ons: {}", text);
    Changing lock(*this);
    status_.message = std::move(text);
    status_.message_error = error;
    ++status_.message_serial;
}

AddonStatus* AddonManager::row(std::string_view name) {
    for (auto& r : status_.addons)
        if (iequal(r.addon.name, name)) return &r;
    return nullptr;
}

void AddonManager::set_row(const AddonStatus& s) {
    Changing lock(*this);
    set_row_locked(s);
}

void AddonManager::set_row_locked(const AddonStatus& s) {
    if (AddonStatus* r = row(s.addon.name)) {
        *r = s;
        return;
    }
    status_.addons.push_back(s);
    std::sort(status_.addons.begin(), status_.addons.end(),
              [](const AddonStatus& a, const AddonStatus& b) { return lower(a.addon.name) < lower(b.addon.name); });
}

void AddonManager::reload_rows() {
    std::vector<AddonStatus> rows;
    for (auto& a : read_installed_addons(env_.data_dir)) {
        AddonStatus s;
        s.modified = modified_addon_files(env_.data_dir, a);
        s.addon = std::move(a);
        rows.push_back(std::move(s));
    }
    Changing lock(*this);
    for (auto& r : rows)
        if (const AddonStatus* old = row(r.addon.name);
            old && old->addon.source == r.addon.source && old->addon.key == r.addon.key) {
            // What this run found out about it stays.
            r.state = old->state;
            r.new_version = old->new_version;
            r.new_caps = old->new_caps;
            r.error = old->error;
            r.removal_reason = old->removal_reason;
        }
    // An add-on whose first install is under way stays listed.
    for (const auto& old : status_.addons)
        if (!old.installed) rows.push_back(old);
    std::sort(rows.begin(), rows.end(),
              [](const AddonStatus& a, const AddonStatus& b) { return lower(a.addon.name) < lower(b.addon.name); });
    status_.addons = std::move(rows);
}

std::optional<std::string> AddonManager::fetch_text(const std::string& url, std::string* error,
                                                   std::uint64_t max_bytes, bool* unreachable) {
    std::string text;
    bool too_large = false;
    auto got = env_.fetch(url, addon_download_allowed, [&](std::span<const std::byte> piece) {
        if (text.size() + piece.size() > max_bytes) {
            too_large = true;
            return false;
        }
        text.append(reinterpret_cast<const char*>(piece.data()), piece.size());
        return !cancel_.load();
    }, [this] { return !cancel_.load(); });
    if (!got.ok) {
        if (error) *error = got.status == 404 ? "404" : got.error;
        // No answer or an HTTP error other than 404 counts as not reachable (a drop mid-body has status 200 but
        // ok false); an answer over the size limit does not.
        if (unreachable) *unreachable = got.status != 404 && !too_large;
        return std::nullopt;
    }
    return text;
}

AddonManager::FetchedManifest AddonManager::fetch_manifest(std::string_view source_text) {
    FetchedManifest result;
    std::string& error = result.error;
    auto source = parse_addon_link(source_text, &error);
    if (!source) return result;
    for (const std::string& url : addon_manifest_urls(*source)) {
        std::string why;
        bool unreachable = false;
        auto text = fetch_text(url, &why, kMaxFetchedText, &unreachable);
        if (!text) {
            if (why == "404") continue; // the next address (no release: the branch's file)
            error = "cannot reach " + addon_source_text(*source) + ": " + why;
            result.unreachable = unreachable;
            return result;
        }
        auto m = parse_addon_manifest(*text, &why);
        if (!m) {
            error = addon_source_text(*source) + ": " + why;
            return result;
        }
        result.text = std::move(*text);
        result.got = std::make_pair(std::move(*m), url);
        return result;
    }
    error = addon_source_text(*source) + " has no " + std::string(kAddonManifestName) +
            ": it is not a Hailstone add-on (or the repository is private)";
    return result;
}

std::optional<ServerManagementAddonTlos> AddonManager::addon_tlos(std::string_view source, bool request) {
    const auto parsed = parse_addon_link(source);
    if (!parsed) return std::nullopt;
    const auto manifest_source = addon_source_text(*parsed);
    const auto identity = plugin::normalize_addon_identity(manifest_source);
    if (!identity) return std::nullopt;
    const auto& repo = *identity;
    const bool main_release = parsed->tag.empty() && parsed->branch.empty();
    const auto key = main_release ? repo : repo + (parsed->tag.empty() ? "#" + parsed->branch : "@" + parsed->tag);
    const auto same_source = [&](std::string_view link) {
        const auto other = parse_addon_link(link);
        return other && plugin::addon_identity(link) == repo &&
               other->tag == parsed->tag && other->branch == parsed->branch;
    };
    std::optional<AddonExpect> expect;
    {
        const std::lock_guard lock(mutex_);
        const auto review = tlo_reviews_.find(key);
        if (review != tlo_reviews_.end() && (!request || review->second.status == "pending")) return review->second;

        const InstalledAddon* installed = nullptr;
        for (const auto& row : status_.addons) {
            if (!row.installed || !same_source(row.addon.source)) continue;
            if (installed) {
                installed = nullptr; // A local install should identify one unambiguous release.
                break;
            }
            installed = &row.addon;
        }
        if (!request && installed) {
            return ServerManagementAddonTlos{repo, installed->version, "ready",
                                             installed->required_tlos, installed->suggested_tlos};
        }
        if (installed && installed->key) expect = AddonExpect{installed->name, *installed->key};
        for (const auto& entry : status_.catalog) {
            if (!same_source(entry.addon.source)) continue;
            if (!request && entry.manifest) {
                const auto& m = *entry.manifest;
                return ServerManagementAddonTlos{repo, m.version_text, "ready", m.required_tlos, m.suggested_tlos};
            }
            if (!expect) expect = AddonExpect{entry.addon.name, entry.addon.key};
            break;
        }
        if (!request) return ServerManagementAddonTlos{repo, {}, "unchecked", {}, {}};

        constexpr std::size_t kMaxReviews = 64;
        if (review == tlo_reviews_.end() && tlo_reviews_.size() >= kMaxReviews) {
            const auto discard = std::find_if(tlo_reviews_.begin(), tlo_reviews_.end(), [](const auto& entry) {
                return entry.second.status != "pending";
            });
            if (discard == tlo_reviews_.end()) return ServerManagementAddonTlos{repo, {}, "unavailable", {}, {}};
            tlo_reviews_.erase(discard);
        }
        tlo_reviews_.insert_or_assign(key, ServerManagementAddonTlos{repo, {}, "pending", {}, {}});
    }
    post([this, key, repo, manifest_source, expect = std::move(expect)] {
        auto manifest = fetch_manifest(manifest_source);
        auto result = ServerManagementAddonTlos{repo, {}, "unavailable", {}, {}};
        if (manifest.got) {
            auto& m = manifest.got->first;
            if (!expect || (iequals(m.name, expect->name) && m.key && *m.key == expect->key)) {
                result = {repo, std::move(m.version_text), "ready", std::move(m.required_tlos), std::move(m.suggested_tlos)};
            }
        }
        const std::lock_guard lock(mutex_);
        tlo_reviews_.insert_or_assign(key, std::move(result));
    });
    return ServerManagementAddonTlos{repo, {}, "pending", {}, {}};
}

std::string AddonManager::manifest_problem(const AddonManifest& m, std::uint32_t* caps) const {
    if (m.min_client) {
        auto running = parse_version(env_.client_version);
        if (running && compare_versions(*running, *m.min_client) < 0)
            return m.name + " " + m.version_text + " needs Hailstone " + m.min_client_text + " or newer";
    }
    if (!m.removal_reason.empty()) return "The repository requests removal: " + m.removal_reason;
    if (!addon_package_to_install(m, env_.platform))
        return m.name + " has no build for " + (env_.platform.empty() ? std::string("this system") : env_.platform);
    // Tools and upscalers request no host capabilities. UI packs use the separately disclosed full-interface
    // trust grant, rather than a script/plugin capability ceiling. A hosted add-on runs with its host's. An animation
    // pack and a scene are data alone.
    if (m.kind == AddonKind::Tool || m.kind == AddonKind::Upscaler || m.kind == AddonKind::Ui ||
        m.kind == AddonKind::Hosted || m.kind == AddonKind::Animation || m.kind == AddonKind::Scene) {
        if (caps) *caps = 0;
        if (!m.key && !env_.settings.allow_unsigned)
            return m.name + " is not signed, and hailstone.ini addons.allow_unsigned is off";
        return {};
    }
    auto c = plugin::parse_caps_strict(joined(m.caps));
    if (!c) return m.name + " asks for a permission this Hailstone does not know: a newer Hailstone may be needed";
    if (*c == 0) return m.name + " does not say what it needs (its manifest's caps)";
    if (caps) *caps = *c;
    if (!m.key && !env_.settings.allow_unsigned)
        return m.name + " is not signed, and hailstone.ini addons.allow_unsigned is off";
    return {};
}

void AddonManager::inspect(std::string link, std::optional<AddonExpect> expect) {
    {
        Changing lock(*this);
        dependency_cards_.clear();
        dependency_offered_.clear();
        dependency_errors_.clear();
    }
    inspect_card(std::move(link), std::move(expect), {});
}

void AddonManager::inspect_for(std::string needed_by, std::vector<Card> cards) {
    {
        Changing lock(*this);
        dependency_cards_.clear();
        dependency_offered_.clear();
        dependency_errors_.clear();
        for (auto& c : cards) {
            if (dependency_cards_.size() >= kMaxDependencyCards) break;
            if (!dependency_offered_.insert(lower(c.expect.name)).second) continue;
            dependency_cards_.push_back(
                {needed_by, c.expect.name, std::move(c.link), std::move(c.expect), c.required});
        }
    }
    next_dependency_card();
}

std::vector<AddonOfferNeed> AddonManager::offer_needs(const AddonManifest& m) {
    std::vector<AddonOfferNeed> out;
    if (m.dependencies.empty()) return out;
    // What is there: being installed first (an update's newer version), then installed, then put in by hand. Only
    // scripts and plugins meet a dependency.
    std::vector<AddonNode> present;
    std::optional<AddonIndex> index;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& r : status_.addons)
            if ((r.state == AddonState::Downloading || r.state == AddonState::Ready) &&
                (r.addon.kind == AddonKind::Script || r.addon.kind == AddonKind::Plugin))
                present.push_back({r.addon.name, parse_version(r.new_version), {}});
        index = status_.index;
    }
    const auto installed = read_installed_addons(env_.data_dir);
    // A switched-off one is there, but does not start: the card says so, and offers no install for it.
    const AddonSwitches switches = addon_switches(env_.data_dir, installed);
    for (const auto& a : installed)
        if (a.kind == AddonKind::Script || a.kind == AddonKind::Plugin)
            present.push_back({a.name, parse_version(a.version), {}, !addon_enabled(a)});
    for (const auto& h : manual_addons({env_.data_dir}, installed))
        present.push_back({h.name, std::nullopt, {}, switches.off(h.kind, h.name)});

    for (const auto& dep : m.dependencies) {
        AddonOfferNeed need;
        need.dependency = dep;
        const std::string verb = dep.required ? "Needs " : "Can use ";
        const std::string what = dep.min_version ? dep.name + " " + dep.min_version_text + " or later" : dep.name;
        const auto problem = addon_dependency_unmet(dep, present);
        const bool switched_off = problem && *problem == AddonDependencyProblem::SwitchedOff;
        need.met = !problem || switched_off;
        if (index)
            for (const auto& e : index->addons)
                if (iequal(e.name, dep.name)) {
                    need.link = e.source;
                    need.expect = AddonExpect{e.name, e.key};
                    break;
                }
        if (need.link.empty()) need.link = dep.source;
        if (switched_off) {
            need.text = verb + what + ": installed, but switched off in Add-ons.";
        } else if (need.met) {
            need.text = verb + what + ": installed.";
        } else if (need.expect) {
            need.text = verb + what + ": offered after this one, from Hailstone's add-on index.";
        } else if (!need.link.empty()) {
            need.text = verb + what + ": offered after this one, from " + need.link + ".";
        } else {
            need.text = verb + what + ", which is not in Hailstone's add-on index: install it yourself.";
        }
        if (!dep.required && !need.met) need.text += " It is optional.";
        out.push_back(std::move(need));
    }
    return out;
}

bool AddonManager::next_dependency_card() {
    DependencyCard card;
    {
        Changing lock(*this);
        if (dependency_cards_.empty()) {
            // The chain is done: what could not be looked at is said last, where the player sees it.
            if (!dependency_errors_.empty()) {
                status_.message = std::exchange(dependency_errors_, {});
                status_.message_error = true;
                ++status_.message_serial;
            }
            return false;
        }
        card = std::move(dependency_cards_.front());
        dependency_cards_.pop_front();
    }
    inspect_card(std::move(card.link), std::move(card.expect), std::move(card.needed_by), card.for_server,
                 card.after_host);
    return true;
}

std::vector<InstalledAddon> AddonManager::staged_addons() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<InstalledAddon> out = installing_;
    for (const Staged& s : staged_) out.push_back(s.addon);
    return out;
}

void AddonManager::inspect_card(std::string link, std::optional<AddonExpect> expect, std::string needed_by,
                                bool for_server, bool after_host) {
    {
        Changing lock(*this);
        status_.inspecting = true;
        status_.offer.reset();
        status_.message = needed_by.empty() ? "Looking at " + link + "..."
                          : for_server      ? "Looking at " + link + ", which " + needed_by + " requires..."
                                            : "Looking at " + link + ", which " + needed_by + " names...";
        status_.message_error = false;
        status_.looking_serial = ++status_.message_serial;
    }
    post([this, link = std::move(link), expect = std::move(expect), needed_by = std::move(needed_by), for_server,
          after_host] {
        std::string error;
        AddonOffer offer;
        offer.link = link;
        offer.suggested = expect.has_value();
        offer.expect = expect;
        offer.needed_by = needed_by;
        offer.for_server = for_server;
        offer.after_host = after_host;
        auto source = parse_addon_link(link, &error);
        FetchedManifest got;
        if (source) {
            offer.source = addon_source_text(*source);
            offer.page = addon_repo_page(*source);
            got = fetch_manifest(offer.source);
            error = got.error;
        }
        if (!got.got) {
            Changing lock(*this);
            status_.inspecting = false;
            // A dependency's card that cannot be had: the next one is offered, and this is said at the end.
            if (!needed_by.empty()) {
                if (!dependency_errors_.empty()) dependency_errors_ += " ";
                dependency_errors_ += needed_by + " names " + link + ", which could not be looked at: " + error + ".";
            }
        }
        if (!got.got && !needed_by.empty()) {
            log::warn("Add-ons: {} names {}: {}", needed_by, link, error);
            next_dependency_card();
            return;
        }
        if (!got.got) return say(error, true);
        offer.manifest = std::move(got.got->first);
        offer.manifest_url = std::move(got.got->second);
        const AddonManifest& m = offer.manifest;
        // A link the player opened to an add-on of the index that passes its checks refreshes that store entry.
        update_catalog_from_inspect(offer.source, m, got.text);
        offer.blocked = manifest_problem(m, &offer.caps);
        // A suggestion is for the add-on the index names, signed with its key: the repository's owner cannot swap
        // in another under the index's word.
        if (expect && !iequal(m.name, expect->name))
            offer.blocked = "this is " + m.name + ", not the " + expect->name + " Hailstone's add-on index names";
        else if (expect && m.key != expect->key)
            offer.blocked = m.name + " is not signed with the key Hailstone's add-on index names for it";
        const auto installed = read_installed_addons(env_.data_dir);
        if (const InstalledAddon* a = find_addon(installed, m.name)) {
            if (!same_repository(a->source, offer.source))
                offer.blocked = "an add-on named " + a->name + " is installed already, from " + a->source;
            else if (a->kind != m.kind)
                offer.blocked = a->name + " is installed as a " + std::string(addon_kind_word(a->kind)) +
                                "; remove it first";
            else if (a->key && m.key != a->key)
                offer.blocked = a->name + " is signed with another key than the one installed: remove it first to "
                                          "trust the new key";
            offer.installed_version = a->version;
            offer.new_caps = offer.caps & ~a->caps;
            offer.modified = modified_addon_files(env_.data_dir, *a);
            // A link may name an older release (a tag) than the one installed: the card says so, and only a second,
            // explicit yes installs it (install_offer(true)).
            if (auto v = parse_version(a->version)) offer.older = compare_versions(m.version, *v) < 0;
        } else if (offer.blocked.empty()) {
            offer.blocked = addon_name_taken(env_.data_dir, installed, m.kind, m.name);
        }
        // A hosted add-on goes in its host's folder: the host is installed first, at a version that offers the slot.
        // The host as it will be: one downloaded and not yet installed counts (its card came first in this chain).
        const auto hosts = addons_with_staged(installed, staged_addons());
        if (offer.blocked.empty()) offer.blocked = hosted_addon_problem(env_.data_dir, hosts, m);
        offer.needs = offer_needs(m);
        // What the host's own card can mend, when that card can be had and was not offered in this chain: offered
        // first, then this card again. Once offered, what is still wrong is said, so the chain cannot go round.
        if (const std::string host_why = hosted_host_problem(hosts, m); !host_why.empty() && offer.blocked == host_why) {
            bool offered = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                offered = dependency_offered_.contains(lower(m.host->name));
            }
            for (AddonOfferNeed& need : offer.needs) {
                if (offered || !iequal(need.dependency.name, m.host->name) || need.link.empty()) continue;
                need.text = "Runs inside " + m.host->name + ": its card comes first, " +
                            (need.expect ? std::string("from Hailstone's add-on index") : "from " + need.link) +
                            ", then this one again.";
                offer.host_first = need;
                offer.blocked.clear();
                break;
            }
        }
        Changing lock(*this);
        status_.inspecting = false;
        status_.offer = std::move(offer);
    });
}

void AddonManager::refresh_index(bool now) {
    if (env_.index_url.empty() || !env_.index_key) return;
    post([this, now] {
        const fs::path cache = addons_dir(env_.data_dir) / "index.txt";
        const fs::path stamp = addons_dir(env_.data_dir) / "index-checked.txt";
        std::string why;
        std::optional<std::uint64_t> kept_serial;
        if (auto text = read_text_file(cache)) {
            // Checked again: the file is the player's to change.
            if (auto index = parse_addon_index(*text, *env_.index_key, &why)) {
                kept_serial = index->serial;
                Changing lock(*this);
                status_.index = std::move(*index);
            } else {
                log::warn("Add-ons: the cached add-on index is not used: {}", why);
            }
        }
        const std::int64_t t = env_.now();
        if (!now && env_.settings.check_hours > 0) {
            if (auto text = read_text_file(stamp)) {
                std::int64_t last = 0;
                std::from_chars(text->data(), text->data() + text->size(), last);
                if (t >= last && t - last < static_cast<std::int64_t>(env_.settings.check_hours) * 3600) return;
            }
        }
        auto text = fetch_text(env_.index_url, &why);
        if (!text) {
            log::info("Add-ons: the add-on index cannot be fetched ({})", why);
            return;
        }
        auto index = parse_addon_index(*text, *env_.index_key, &why);
        if (!index) {
            log::warn("Add-ons: the add-on index is refused: {}", why);
            return;
        }
        // Signed is not enough: an older signed index, served again, would bring back what a later one took out.
        if (std::string older = addon_index_older(kept_serial, index->serial); !older.empty()) {
            log::warn("Add-ons: the fetched add-on index is refused, the one kept stays: {}", older);
            return;
        }
        std::error_code ec;
        fs::create_directories(cache.parent_path(), ec);
        write_file_atomic(cache, *text);
        write_file_atomic(stamp, std::to_string(t) + "\n");
        log::info("Add-ons: the add-on index lists {} add-ons", index->addons.size());
        Changing lock(*this);
        status_.index = std::move(*index);
    });
}

void AddonManager::refresh_server_index(bool now) {
    if (env_.server_index_url.empty() || !env_.index_key) return;
    {
        Changing lock(*this);
        status_.server_index_fetching = true;
    }
    post([this, now] {
        const fs::path cache = env_.data_dir / "server-index.txt";
        const fs::path stamp = env_.data_dir / "server-index-checked.txt";
        std::string why;
        std::optional<std::uint64_t> kept_serial;
        if (auto text = read_text_file(cache)) {
            // Checked again: the file is the player's to change.
            if (auto index = parse_server_index(*text, *env_.index_key, &why)) {
                kept_serial = index->serial;
                Changing lock(*this);
                status_.server_index = std::move(*index);
            } else {
                log::warn("Servers: the cached server index is not used: {}", why);
            }
        }
        auto done = [this](std::string error) {
            Changing lock(*this);
            status_.server_index_fetching = false;
            status_.server_index_error = std::move(error);
        };
        const std::int64_t t = env_.now();
        if (!now && env_.settings.check_hours > 0) {
            if (auto text = read_text_file(stamp)) {
                std::int64_t last = 0;
                std::from_chars(text->data(), text->data() + text->size(), last);
                if (t >= last && t - last < static_cast<std::int64_t>(env_.settings.check_hours) * 3600)
                    return done({});
            }
        }
        auto text = fetch_text(env_.server_index_url, &why, kMaxServerIndexBytes);
        if (!text) {
            log::info("Servers: the server index cannot be fetched ({})", why);
            return done("The list of servers could not be fetched. Check your connection and try again.");
        }
        auto index = parse_server_index(*text, *env_.index_key, &why);
        if (!index) {
            log::warn("Servers: the server index is refused: {}", why);
            return done("The list of servers that was fetched is not valid: " + why + ".");
        }
        // Signed is not enough: an older signed index, served again, would bring back a server a later one took out.
        if (std::string older = addon_index_older(kept_serial, index->serial); !older.empty()) {
            log::warn("Servers: the fetched server index is refused, the one kept stays: {}", older);
            return done({});
        }
        std::error_code ec;
        fs::create_directories(cache.parent_path(), ec);
        write_file_atomic(cache, *text);
        write_file_atomic(stamp, std::to_string(t) + "\n");
        log::info("Servers: the server index lists {} servers", index->servers.size());
        Changing lock(*this);
        status_.server_index = std::move(*index);
        status_.server_index_fetching = false;
        status_.server_index_error.clear();
    });
}

AddonCatalogEntry AddonManager::catalog_entry_for(const AddonIndex& index, const AddonIndexAddon& a) const {
    AddonCatalogEntry e;
    e.addon = a;
    for (const auto& w : index.worlds)
        if (w.addon == a.name && std::find(e.worlds.begin(), e.worlds.end(), w.world) == e.worlds.end())
            e.worlds.push_back(w.world);
    return e;
}

bool AddonManager::set_catalog_manifest(AddonCatalogEntry& entry, AddonManifest manifest) const {
    const AddonIndexAddon& a = entry.addon;
    if (!iequal(manifest.name, a.name)) {
        entry.problem = a.source + " holds " + manifest.name + ", not the " + a.name + " the index names";
        return false;
    }
    if (manifest.key != a.key) {
        entry.problem = a.name + " is not signed with the key the index names for it";
        return false;
    }
    entry.problem = manifest_problem(manifest, nullptr);
    entry.manifest = std::move(manifest);
    return true;
}

std::optional<AddonManifest> AddonManager::kept_catalog_manifest(const AddonIndexAddon& a, std::string* raw) const {
    for (const AddonCatalogRecord& record : catalog_cache_) {
        if (!same_source(record.source, a.source)) continue;
        auto manifest = parse_addon_manifest(record.manifest);
        if (!manifest || !iequal(manifest->name, a.name) || manifest->key != a.key) continue;
        if (raw) *raw = record.manifest;
        return manifest;
    }
    return std::nullopt;
}

void AddonManager::load_catalog_cache() {
    catalog_loaded_ = true;
    const fs::path file = addons_dir(env_.data_dir) / "catalog.txt";
    auto text = read_text_file(file);
    if (!text) return;
    std::string why;
    auto cache = parse_addon_catalog(*text, &why);
    if (!cache) {
        log::info("Add-ons: the catalog cache is not used: {}", why);
        return;
    }
    catalog_cache_ = std::move(cache->records);
    catalog_fetched_ = cache->fetched;
}

void AddonManager::save_catalog_cache() {
    const std::string text = format_addon_catalog(AddonCatalogCache{catalog_fetched_, catalog_cache_});
    if (text.empty()) {
        log::info("Add-ons: the catalog cache is not written: it is over its limits");
        return;
    }
    write_file_atomic(addons_dir(env_.data_dir) / "catalog.txt", text);
}

AddonCatalogEntry AddonManager::kept_catalog_entry(const AddonIndex& index, const AddonIndexAddon& a,
                                                   const KeptManifest& kept) const {
    AddonCatalogEntry e = catalog_entry_for(index, a);
    (void)set_catalog_manifest(e, kept.manifest);
    return e;
}

AddonManager::CatalogMerge AddonManager::merge_catalog(const AddonIndex& index,
                                                      const std::vector<std::optional<KeptManifest>>& kept,
                                                      const std::vector<std::size_t>& todo,
                                                      const std::vector<FetchedManifest>& results) const {
    const std::vector<AddonIndexAddon>& addons = index.addons;
    std::vector<char> fetched_here(addons.size(), 0);
    for (const std::size_t i : todo) fetched_here[i] = 1;
    CatalogMerge out;
    out.catalog.reserve(addons.size());
    out.records.reserve(addons.size());
    for (std::size_t i = 0; i < addons.size(); ++i) {
        if (!fetched_here[i]) {
            out.catalog.push_back(kept_catalog_entry(index, addons[i], *kept[i]));
            out.records.push_back({addons[i].source, kept[i]->raw});
            continue;
        }
        const FetchedManifest& r = results[i];
        if (r.got) {
            AddonCatalogEntry e = catalog_entry_for(index, addons[i]);
            AddonManifest manifest = r.got->first;
            if (set_catalog_manifest(e, std::move(manifest))) out.records.push_back({addons[i].source, r.text});
            out.catalog.push_back(std::move(e));
        } else if (r.unreachable && kept[i]) {
            out.catalog.push_back(kept_catalog_entry(index, addons[i], *kept[i]));
            out.records.push_back({addons[i].source, kept[i]->raw});
        } else {
            AddonCatalogEntry e = catalog_entry_for(index, addons[i]);
            e.problem = r.error;
            out.catalog.push_back(std::move(e));
        }
    }
    return out;
}

void AddonManager::publish_catalog(std::vector<AddonCatalogEntry> catalog, std::string error) {
    Changing lock(*this);
    status_.catalog = std::move(catalog);
    status_.catalog_error = std::move(error);
    status_.browsing = false;
    status_.browsed = true;
}

void AddonManager::update_catalog_from_inspect(std::string_view source, const AddonManifest& manifest,
                                               std::string_view raw) {
    if (raw.empty()) return;
    std::optional<AddonIndexAddon> match;
    {
        std::lock_guard lock(mutex_);
        if (status_.index) {
            for (const AddonIndexAddon& a : status_.index->addons) {
                if (!same_source(a.source, source)) continue;
                if (!iequal(manifest.name, a.name) || manifest.key != a.key) continue;
                match = a;
                break;
            }
        }
    }
    if (!match) return;
    if (!catalog_loaded_) load_catalog_cache();
    bool replaced = false;
    for (AddonCatalogRecord& record : catalog_cache_) {
        if (!same_source(record.source, match->source)) continue;
        record.source = match->source;
        record.manifest = std::string(raw);
        replaced = true;
    }
    if (!replaced) catalog_cache_.push_back({match->source, std::string(raw)});
    save_catalog_cache();
    const std::string problem = manifest_problem(manifest, nullptr);
    Changing lock(*this);
    for (AddonCatalogEntry& e : status_.catalog) {
        if (!iequal(e.addon.name, match->name) || !same_source(e.addon.source, match->source)) continue;
        e.manifest = manifest;
        e.problem = problem;
    }
}

void AddonManager::browse(bool again) {
    {
        Changing lock(*this);
        if (catalog_job_ || status_.browsing || (status_.browsed && !again)) return;
        status_.browsing = true;
        catalog_job_ = true;
    }
    post([this, again] { run_browse(again); });
}

void AddonManager::run_browse(bool again) {
    auto finish = [this] {
        std::lock_guard lock(mutex_);
        catalog_job_ = false;
    };
    std::optional<AddonIndex> index;
    {
        std::lock_guard lock(mutex_);
        index = status_.index;
    }
    if (!index) {
        log::info("Add-ons: the store lists 0 add-ons");
        publish_catalog({}, "The list of add-ons could not be fetched. Check your connection and try again.");
        finish();
        return;
    }
    if (!catalog_loaded_) load_catalog_cache();
    if (cancel_.load()) {
        finish();
        return;
    }
    const std::vector<AddonIndexAddon>& addons = index->addons;
    std::vector<std::optional<KeptManifest>> kept(addons.size());
    bool any_kept = false;
    for (std::size_t i = 0; i < addons.size(); ++i) {
        std::string raw;
        if (auto manifest = kept_catalog_manifest(addons[i], &raw)) {
            kept[i] = KeptManifest{std::move(raw), std::move(*manifest)};
            any_kept = true;
        }
    }
    bool fresh_mode = false;
    if (!again && any_kept) {
        std::vector<AddonCatalogEntry> shown;
        for (std::size_t i = 0; i < addons.size(); ++i)
            if (kept[i]) shown.push_back(kept_catalog_entry(*index, addons[i], *kept[i]));
        publish_catalog(std::move(shown));
        const std::int64_t t = env_.now();
        fresh_mode = catalog_fetched_ && env_.settings.check_hours > 0 && t >= *catalog_fetched_ &&
                     t - *catalog_fetched_ < static_cast<std::int64_t>(env_.settings.check_hours) * 3600;
    }
    std::vector<std::size_t> todo;
    for (std::size_t i = 0; i < addons.size(); ++i)
        if (!fresh_mode || !kept[i]) todo.push_back(i);
    if (fresh_mode && todo.empty()) {
        catalog_cache_.clear();
        for (std::size_t i = 0; i < addons.size(); ++i)
            if (kept[i]) catalog_cache_.push_back({addons[i].source, kept[i]->raw});
        save_catalog_cache();
        log::info("Add-ons: the store lists {} add-ons", addons.size());
        finish();
        return;
    }
    std::vector<FetchedManifest> results(addons.size());
    if (!todo.empty()) {
        fetch_side_by_side(todo.size(), [&](std::size_t k) {
            const std::size_t i = todo[k];
            results[i] = fetch_manifest(addons[i].source);
        });
    }
    if (cancel_.load()) {
        finish();
        return;
    }
    CatalogMerge merged = merge_catalog(*index, kept, todo, results);
    catalog_cache_ = std::move(merged.records);
    // A list none of whose manifests could be reached (no network) is as old as it was: the next look tries again.
    const bool reached = todo.empty() || std::any_of(todo.begin(), todo.end(), [&](std::size_t i) {
        return !results[i].unreachable;
    });
    if (!fresh_mode && reached) catalog_fetched_ = env_.now();
    log::info("Add-ons: the store lists {} add-ons", merged.catalog.size());
    publish_catalog(std::move(merged.catalog));
    save_catalog_cache();
    finish();
}

void AddonManager::cancel_offer() {
    bool chain = false;
    {
        Changing lock(*this);
        chain = status_.offer && (!status_.offer->needed_by.empty() || status_.offer->after_host);
        status_.offer.reset();
        if (!chain) {
            dependency_cards_.clear();
            dependency_offered_.clear();
            dependency_errors_.clear();
        }
    }
    if (chain) next_dependency_card();
}

std::optional<AddonManager::Staged> AddonManager::download(const AddonManifest& m, const std::string& manifest_url,
                                                           const std::string& source, std::uint32_t caps,
                                                           bool auto_update, std::string* error) {
    const AddonPackage* p = addon_package_to_install(m, env_.platform);
    if (!p) {
        if (error) *error = "no package for " + env_.platform;
        return std::nullopt;
    }
    const fs::path dir = addons_dir(env_.data_dir) / "download";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / (to_hex(p->sha256) + ".zip");
    if (!package_file_matches(file, p->size, p->sha256)) {
        const fs::path part = dir / (to_hex(p->sha256) + ".part");
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + part.string();
            return std::nullopt;
        }
        std::uint64_t received = 0;
        bool too_large = false;
        log::info("Add-ons: downloading {} {} ({} bytes)", m.name, m.version_text, p->size);
        auto got = env_.fetch(addon_url_beside(manifest_url, p->file), addon_download_allowed,
                              [&](std::span<const std::byte> piece) {
                                  received += piece.size();
                                  if (received > p->size) {
                                      too_large = true;
                                      return false;
                                  }
                                  out.write(reinterpret_cast<const char*>(piece.data()),
                                            static_cast<std::streamsize>(piece.size()));
                                  return static_cast<bool>(out) && !cancel_.load();
                              },
                              [this] { return !cancel_.load(); });
        out.close();
        if (!got.ok || !package_file_matches(part, p->size, p->sha256)) {
            fs::remove(part, ec);
            if (error)
                *error = got.ok || too_large ? "the package does not match its manifest (size or SHA-256)" : got.error;
            return std::nullopt;
        }
        fs::rename(part, file, ec);
        if (ec) {
            if (error) *error = "cannot keep " + file.string() + ": " + ec.message();
            return std::nullopt;
        }
    }
    auto files = unpack_addon(env_.data_dir, m, file, env_.platform, error, staged_addons());
    if (!files) return std::nullopt;
    InstalledAddon a;
    a.name = m.name;
    a.kind = m.kind;
    a.source = source;
    a.version = m.version_text;
    a.caps = caps;
    a.key = m.key;
    a.auto_update = auto_update;
    a.autoload = m.autoload;
    a.enabled = m.autoload;
    a.author = m.author;
    a.title = m.title;
    a.description = m.description;
    a.notes = m.notes;
    a.files = std::move(*files);
    a.required_tlos = m.required_tlos;
    a.suggested_tlos = m.suggested_tlos;
    a.dependencies = m.dependencies;
    a.hosts = m.hosts;
    a.pack_key = m.pack_key;
    if (m.host) a.host = m.host->name;
    a.slot = m.slot;
    a.ingame = m.ingame;
    return Staged{std::move(a), file};
}

void AddonManager::install_offer(bool older_ok) {
    std::optional<AddonOffer> offer;
    {
        Changing lock(*this);
        // An older version than the one installed only on the player's word that it is the older one they want: the
        // card stays up until they give it or cancel.
        if (status_.offer && status_.offer->older && !older_ok) {
            const std::string why = status_.offer->manifest.name + " " + status_.offer->manifest.version_text +
                                    " is older than the one installed (" + status_.offer->installed_version +
                                    "): confirm that you want to go back to it";
            status_.message = why;
            status_.message_error = true;
            ++status_.message_serial;
            return;
        }
        offer = std::move(status_.offer);
        status_.offer.reset();
    }
    if (!offer || !offer->blocked.empty()) return;
    // Its host first: the host's card, then this one again, looked at afresh once the host is downloaded. Nothing of
    // this one is downloaded now.
    if (offer->host_first) {
        {
            Changing lock(*this);
            if (offer->needed_by.empty() && !offer->after_host) {
                dependency_cards_.clear();
                dependency_offered_.clear();
                dependency_errors_.clear();
            }
            const AddonOfferNeed& host = *offer->host_first;
            dependency_offered_.insert(lower(host.dependency.name));
            dependency_cards_.push_front(
                {offer->needed_by, offer->manifest.name, offer->link, offer->expect, offer->for_server, true});
            dependency_cards_.push_front({offer->manifest.name, host.dependency.name, host.link, host.expect});
        }
        next_dependency_card();
        return;
    }
    const AddonManifest& m = offer->manifest;
    // Its row at once, as it downloads.
    AddonStatus s;
    bool busy = false;
    {
        Changing lock(*this);
        if (const AddonStatus* r = row(m.name)) {
            // One downloading, or staged for install_ready (which moves it out of addons/new/<name>/ while a new
            // download would unpack there): this one waits until that is done, as check_one does.
            busy = r->state == AddonState::Ready || r->state == AddonState::Downloading;
            s = *r;
        }
        if (!busy) removed_.erase(lower(m.name)); // the player installs it again
    }
    if (busy)
        return say(m.name + " is already being installed: install it again once that is done", true);
    const bool update = s.installed && !s.addon.name.empty();
    if (!update) {
        s.installed = false;
        s.addon.name = m.name;
        s.addon.kind = m.kind;
        s.addon.source = offer->source;
        s.addon.version = m.version_text;
        s.addon.caps = offer->caps;
        s.addon.author = m.author;
        s.addon.title = m.title;
        s.addon.description = m.description;
        s.addon.required_tlos = m.required_tlos;
        s.addon.suggested_tlos = m.suggested_tlos;
        s.addon.dependencies = m.dependencies;
    }
    s.state = AddonState::Downloading;
    s.new_version = m.version_text;
    s.error.clear();
    set_row(s);
    // Its dependencies not yet there, each on its own card after this one: a chain the player started with their
    // own card begins afresh, and each name is offered once in it.
    {
        Changing lock(*this);
        if (offer->needed_by.empty() && !offer->after_host) {
            dependency_cards_.clear();
            dependency_offered_.clear();
            dependency_errors_.clear();
        }
        dependency_offered_.insert(lower(m.name));
        for (const auto& need : offer->needs) {
            if (need.met || need.link.empty() || dependency_offered_.contains(lower(need.dependency.name))) continue;
            if (dependency_cards_.size() >= kMaxDependencyCards) break;
            dependency_offered_.insert(lower(need.dependency.name));
            dependency_cards_.push_back({m.name, need.dependency.name, need.link, need.expect});
        }
    }
    post([this, offer = std::move(*offer), s, update]() mutable {
        std::string error;
        auto a = download(offer.manifest, offer.manifest_url, offer.source, offer.caps,
                          update && s.addon.auto_update, &error);
        if (!a) {
            s.state = AddonState::Failed;
            s.error = error;
            set_row(s);
            return say(offer.manifest.name + " was not installed: " + error, true);
        }
        s.state = AddonState::Ready;
        set_row(s);
        Changing lock(*this);
        std::erase_if(staged_, [&](const Staged& st) { return iequal(st.addon.name, a->addon.name); });
        staged_.push_back(std::move(*a));
    });
    next_dependency_card();
}

void AddonManager::check_updates(bool now) {
    if (!now && !env_.settings.check) return;
    if (now) say("Looking for newer versions...", false);
    post([this, now] {
        const fs::path stamp = addons_dir(env_.data_dir) / "checked.txt";
        const std::int64_t t = env_.now();
        if (!now && env_.settings.check_hours > 0) {
            if (auto text = read_text_file(stamp)) {
                std::int64_t last = 0;
                std::from_chars(text->data(), text->data() + text->size(), last);
                if (t >= last && t - last < static_cast<std::int64_t>(env_.settings.check_hours) * 3600) {
                    log::info("Add-ons: checked less than {} hours ago (addons.check_hours)", env_.settings.check_hours);
                    return;
                }
            }
        }
        const auto installed = read_installed_addons(env_.data_dir);
        if (installed.empty()) {
            if (now) say("No add-ons are installed", false);
            return;
        }
        {
            Changing lock(*this);
            status_.checking_updates = true;
        }
        // The manifests are fetched side by side first. Rows that will be checked show Checking from the start, under
        // the same lock remove() looks at them with; rows check_one would skip are left alone.
        std::vector<char> marked(installed.size(), 0);
        std::vector<AddonStatus> before(installed.size());
        std::vector<std::size_t> todo;
        {
            Changing lock(*this);
            for (std::size_t i = 0; i < installed.size(); ++i) {
                const InstalledAddon& a = installed[i];
                if (removed_.contains(lower(a.name))) continue;
                AddonStatus s;
                if (const AddonStatus* r = row(a.name)) {
                    if (r->state == AddonState::Ready || r->state == AddonState::Downloading) continue;
                    s = *r;
                    before[i] = *r;
                }
                marked[i] = 1;
                s.addon = a;
                s.installed = true;
                s.state = AddonState::Checking;
                s.error.clear();
                set_row_locked(s);
                todo.push_back(i);
            }
        }
        std::vector<FetchedManifest> fetched(installed.size());
        if (!todo.empty()) {
            fetch_side_by_side(todo.size(), [&](std::size_t k) {
                if (cancel_.load()) return;
                const std::size_t i = todo[k];
                fetched[i] = fetch_manifest(installed[i].source);
            });
        }
        auto restore_checking = [&] {
            Changing lock(*this);
            for (std::size_t i = 0; i < installed.size(); ++i) {
                if (!marked[i]) continue;
                const AddonStatus* r = row(installed[i].name);
                if (!r || r->state != AddonState::Checking) continue;
                if (before[i].addon.name.empty())
                    std::erase_if(status_.addons,
                                  [&](const AddonStatus& x) { return iequal(x.addon.name, installed[i].name); });
                else
                    *row(installed[i].name) = before[i];
            }
        };
        if (cancel_.load()) {
            restore_checking();
            Changing lock(*this);
            status_.checking_updates = false;
            return;
        }
        int found = 0;
        for (std::size_t i = 0; i < installed.size(); ++i) {
            if (cancel_.load()) break;
            const bool prefetched = marked[i] != 0;
            found += check_one(installed[i], std::nullopt, prefetched ? &fetched[i] : nullptr,
                               prefetched ? std::string_view(installed[i].source) : std::string_view{});
        }
        if (cancel_.load()) restore_checking();
        if (!cancel_) write_file_atomic(stamp, std::to_string(t) + "\n");
        bool removal = false, incomplete = false;
        {
            Changing lock(*this);
            status_.checking_updates = false;
            removal = std::any_of(status_.addons.begin(), status_.addons.end(), [](const AddonStatus& row) {
                return row.state == AddonState::RemovalRequested && !row.removal_kept();
            });
            incomplete = std::any_of(status_.addons.begin(), status_.addons.end(), [](const AddonStatus& row) {
                return row.state == AddonState::Failed ||
                       (row.state == AddonState::Blocked && row.new_version.empty());
            });
        }
        if (!now) return; // the login notification and the rows show what the startup check found
        if (removal) {
            say(found == 0 ? "Review removal requests in My add-ons"
                           : "Review updates and removal requests in My add-ons", false);
        } else if (found > 0) {
            say(found == 1 ? "A newer version of 1 add-on was found"
                           : "Newer versions of " + std::to_string(found) + " add-ons were found", false);
        } else if (incomplete) {
            say("Some add-ons could not be checked. See My add-ons.", true);
        } else {
            say("Every add-on is up to date", false);
        }
    });
}

void AddonManager::update(std::string name, std::uint32_t approved_caps, std::string approved_version) {
    post([this, name = std::move(name), approval = Approval{approved_caps, std::move(approved_version)}] {
        const auto installed = read_installed_addons(env_.data_dir);
        if (const InstalledAddon* a = find_addon(installed, name)) (void)check_one(*a, approval);
    });
}

// The newer version of an installed add-on: checked, and downloaded when nothing stands in its way (`approved`: the
// player asked, which approves the capabilities they saw and overwrites their changes). A manifest that now asks for
// more than they saw, or names another version, is not taken on that approval: its row shows what it is now.
int AddonManager::check_one(const InstalledAddon& listed, const std::optional<Approval>& approved,
                            const FetchedManifest* prefetched, std::string_view prefetched_source) {
    bool force = approved.has_value();
    AddonStatus s;
    {
        // The row turns Checking under the same lock remove() looks at it with: from here on a removal waits, and an
        // add-on removed since `listed` was read is left alone.
        Changing lock(*this);
        if (removed_.contains(lower(listed.name))) return 0;
        if (const AddonStatus* r = row(listed.name)) {
            if (r->state == AddonState::Ready || r->state == AddonState::Downloading) return 1;
            s = *r;
        }
        s.addon = listed;
        s.installed = true;
        s.state = AddonState::Checking;
        s.error.clear();
        set_row_locked(s);
    }
    // installed.txt as it is now (the list the caller read may be older: auto-update switched since, say).
    const auto now_installed = read_installed_addons(env_.data_dir);
    const InstalledAddon* current = find_addon(now_installed, listed.name);
    if (!current) {
        Changing lock(*this);
        std::erase_if(status_.addons, [&](const AddonStatus& r) { return iequal(r.addon.name, listed.name); });
        return 0;
    }
    const InstalledAddon a = *current;
    s.addon = a;
    s.removal_reason.clear();
    s.new_version.clear();
    s.new_caps = 0;
    std::string error;
    FetchedManifest local;
    const FetchedManifest* got = &local;
    if (prefetched && same_source(prefetched_source, a.source))
        got = prefetched;
    else
        local = fetch_manifest(a.source);
    if (!got->got) {
        s.state = AddonState::Failed;
        s.error = got->error;
        set_row(s);
        return 0;
    }
    const AddonManifest& m = got->got->first;
    s.modified = modified_addon_files(env_.data_dir, a);
    if (!iequal(m.name, a.name) || m.kind != a.kind) {
        s.state = AddonState::Blocked;
        s.error = a.source + " now holds another add-on (" + m.name + ")";
        set_row(s);
        return 0;
    }
    if (!m.removal_reason.empty()) {
        if ((a.key && a.key != m.key) || (!m.key && !env_.settings.allow_unsigned)) {
            s.state = AddonState::Blocked;
            s.error = "The removal request could not be verified with this add-on's signing settings.";
        } else {
            const auto running = parse_version(env_.client_version);
            if (m.min_client && running && compare_versions(*running, *m.min_client) < 0) {
                s.state = AddonState::UpToDate;
            } else {
                s.state = AddonState::RemovalRequested;
                s.removal_reason = m.removal_reason;
            }
        }
        Changing lock(*this);
        // Keep may have finished saving while the manifest was being fetched.
        if (const AddonStatus* latest = row(a.name);
            latest && latest->addon.source == a.source && latest->addon.key == a.key &&
            !s.removal_reason.empty() && latest->addon.kept_removal == sha256(s.removal_reason))
            s.addon.kept_removal = latest->addon.kept_removal;
        set_row_locked(s);
        return 0;
    }
    if (!newer(m.version, a.version)) {
        s.state = AddonState::UpToDate;
        set_row(s);
        return 0;
    }
    s.new_version = m.version_text;
    std::uint32_t caps = 0;
    if (std::string problem = manifest_problem(m, &caps); !problem.empty()) {
        s.state = AddonState::Blocked;
        s.error = problem;
        set_row(s);
        return 1;
    }
    if (a.key && m.key != a.key) {
        s.state = AddonState::Blocked;
        s.error = m.key ? "signed with another key than the one installed: not updated (remove it and install it "
                          "again to trust the new key)"
                        : "no longer signed: not updated";
        set_row(s);
        return 1;
    }
    s.new_caps = caps;
    if (force && ((caps & ~approved->caps) != 0 || (!approved->version.empty() && approved->version != m.version_text))) {
        force = false;
        say(a.name + " changed since you looked at it (" + m.version_text +
                (caps & ~approved->caps ? ", asking for more than you approved" : "") +
                "): review it again before you update it",
            true);
    }
    if (!force) {
        if (caps & ~a.caps) {
            s.state = AddonState::NeedsApproval;
            set_row(s);
            return 1;
        }
        if (!s.modified.empty()) {
            s.state = AddonState::Modified;
            set_row(s);
            return 1;
        }
        // (read again: the player may have switched it off while the manifest was fetched)
        if (!auto_update_on(env_.data_dir, a.name)) {
            s.state = AddonState::Available;
            set_row(s);
            return 1;
        }
    }
    s.state = AddonState::Downloading;
    set_row(s);
    // The capabilities the player has now seen and accepted: the newer version's (an update that asks for less
    // lowers the ceiling with it).
    auto next = download(m, got->got->second, a.source, caps, a.auto_update, &error);
    if (!next) {
        s.state = AddonState::Failed;
        s.error = error;
        set_row(s);
        say(a.name + " was not updated: " + error, true);
        return 1;
    }
    next->automatic = !force;
    Changing lock(*this);
    s.state = AddonState::Ready;
    set_row_locked(s);
    std::erase_if(staged_, [&](const Staged& st) { return iequal(st.addon.name, next->addon.name); });
    staged_.push_back(std::move(*next));
    return 1;
}

void AddonManager::keep_removal(std::string_view name, std::string_view reason) {
    Changing lock(*this);
    const AddonStatus* current = row(name);
    if (status_.moving || !current || current->state != AddonState::RemovalRequested ||
        current->removal_reason != reason || current->removal_kept())
        return;
    start_moving_locked([this, addon = current->addon, digest = sha256(reason)] {
        const bool saved = set_addon_kept_removal(env_.data_dir, addon, digest);
        if (saved) {
            Changing saved_lock(*this);
            if (AddonStatus* latest = row(addon.name);
                latest && latest->addon.source == addon.source && latest->addon.key == addon.key)
                latest->addon.kept_removal = digest;
        }
        say(saved ? addon.name + " was kept installed" : "Could not save the choice to keep " + addon.name, !saved);
    });
}

void AddonManager::set_auto_update(std::string_view name, bool on) {
    if (moving()) {
        say("Add-ons are being installed or removed: switch auto-update again in a moment", true);
        return;
    }
    if (!set_addon_auto_update(env_.data_dir, name, on)) return;
    Changing lock(*this);
    if (AddonStatus* r = row(name)) r->addon.auto_update = on;
}

bool AddonManager::set_enabled(std::string_view name, bool on) {
    if (moving()) return false;
    if (!set_addon_enabled(env_.data_dir, name, on)) return false;
    Changing lock(*this);
    if (AddonStatus* r = row(name)) {
        if (addon_managed(r->addon)) r->addon.enabled = on;
        else r->addon.switched_off = !on;
    }
    ++status_.serial;
    return true;
}

bool AddonManager::set_cfg_lines(std::string_view name, const std::vector<std::string>& asked,
                                 const std::vector<AddonCfgLine>& added) {
    if (moving()) return false;
    if (!set_addon_cfg(env_.data_dir, name, asked, added)) return false;
    Changing lock(*this);
    if (AddonStatus* r = row(name)) {
        r->addon.ingame_asked = asked;
        r->addon.ingame_added = added;
    }
    return true;
}

bool AddonManager::remove(std::string_view name, std::string* error, bool take_lines) {
    if (moving()) {
        if (error) *error = "add-ons are being installed or removed: wait a moment";
        return false;
    }
    return remove_now(name, error, take_lines);
}

bool AddonManager::remove_now(std::string_view name, std::string* error, bool take_lines) {
    {
        Changing lock(*this);
        const AddonStatus* r = row(name);
        if (r && (r->state == AddonState::Downloading || r->state == AddonState::Checking)) {
            if (error) *error = r->addon.name + " is being downloaded: wait a moment";
            return false;
        }
        // Marked before the files go, under the lock check_one() turns a row Checking with: a check already under way
        // with an older list skips it.
        removed_.insert(lower(name));
    }
    std::string still;
    if (!remove_addon_with_lines(env_.data_dir, name, take_lines, &still, error)) {
        Changing lock(*this);
        removed_.erase(lower(name));
        return false;
    }
    Changing lock(*this);
    std::erase_if(staged_, [&](const Staged& st) { return iequal(st.addon.name, name); });
    std::erase_if(status_.addons, [&](const AddonStatus& r) { return iequal(r.addon.name, name); });
    ++status_.serial;
    status_.message = std::string(name) + " is removed";
    if (!still.empty()) status_.message += ", but its line could not be taken out of " + still;
    status_.message_error = !still.empty();
    ++status_.message_serial;
    return true;
}

bool AddonManager::has_ready() const {
    std::lock_guard lock(mutex_);
    return !staged_.empty();
}

bool AddonManager::start_moving_locked(std::function<void()> job) {
    if (status_.moving) return false;
    // The last mover set moving false as its last step under the lock: what is left of it ends at once.
    if (mover_.joinable()) mover_.join();
    status_.moving = true;
    mover_ = std::thread([this, job = std::move(job)] {
        platform::name_thread("add-on install");
        platform::CrashStack crash_stack;
        if (env_.on_move) env_.on_move();
        job();
        {
            Changing lock(*this);
            status_.moving = false;
        }
        moved_.notify_all();
    });
    return true;
}

bool AddonManager::start_install() {
    Changing lock(*this);
    if (staged_.empty()) return false;
    std::string names;
    for (const auto& st : staged_) names += (names.empty() ? "" : ", ") + st.addon.name;
    if (!start_moving_locked([this] { install_ready(); })) return false;
    status_.message = "Installing " + names + "...";
    status_.message_error = false;
    ++status_.message_serial;
    return true;
}

bool AddonManager::start_remove(std::string name, std::string* error, bool take_lines) {
    Changing lock(*this);
    const AddonStatus* r = row(name);
    if (r && (r->state == AddonState::Downloading || r->state == AddonState::Checking)) {
        if (error) *error = r->addon.name + " is being downloaded: wait a moment";
        return false;
    }
    if (status_.moving) {
        if (error) *error = "add-ons are being installed or removed: wait a moment";
        return false;
    }
    start_moving_locked([this, name, take_lines] {
        std::string why;
        if (!remove_now(name, &why, take_lines)) say(name + " was not removed: " + why, true);
    });
    status_.message = "Removing " + name + "...";
    status_.message_error = false;
    ++status_.message_serial;
    return true;
}

bool AddonManager::start_delete(fs::path work, std::string name) {
    Changing lock(*this);
    return start_moving_locked([this, work = std::move(work), name = std::move(name)] {
        std::error_code ec;
        fs::remove_all(work, ec); // it does not follow links inside
        if (!ec) return;
        log::warn("Add-ons: {} is left: {}", path_utf8(work), ec.message());
        say(name + " is deleted, but some of its files are still in addons/new. They go at the next start.", true);
    });
}

bool AddonManager::moving() const {
    std::lock_guard lock(mutex_);
    return status_.moving;
}

void AddonManager::wait_moves() {
    std::unique_lock lock(mutex_);
    moved_.wait(lock, [this] { return !status_.moving; });
    // (the mover's last step was under the lock: joining it now waits for no work)
    if (mover_.joinable()) mover_.join();
}

std::vector<std::string> AddonManager::install_ready() {
    // Another Hailstone installing or removing add-ons in this folder: everything staged waits for a later frame.
    const auto folder_lock = lock_addons(env_.data_dir);
    if (!folder_lock) return {};
    std::vector<Staged> staged;
    {
        Changing lock(*this);
        staged.swap(staged_);
        // A host before what it hosts: a hosted add-on downloaded after its host's card goes into its folder.
        std::stable_partition(staged.begin(), staged.end(),
                              [](const Staged& s) { return s.addon.kind != AddonKind::Hosted; });
        // Still a host for a card looked at meanwhile, until installed.txt has it.
        for (const Staged& s : staged) installing_.push_back(s.addon);
    }
    std::vector<std::string> done;
    for (auto& st : staged) {
        {
            Changing lock(*this);
            if (removed_.contains(lower(st.addon.name))) continue; // removed after it was staged
        }
        if (st.automatic) {
            // Auto-update switched off after the download began: offered, not installed.
            const auto all = read_installed_addons(env_.data_dir);
            const InstalledAddon* cur = find_addon(all, st.addon.name);
            if (!cur) continue; // no longer installed
            if (!cur->auto_update) {
                Changing lock(*this);
                if (AddonStatus* r = row(st.addon.name)) r->state = AddonState::Available;
                continue;
            }
        }
        std::string error;
        {
            // The row shows the switch as installed.txt has it (apply_addon keeps the installed entry's).
            const auto all = read_installed_addons(env_.data_dir);
            if (const InstalledAddon* cur = find_addon(all, st.addon.name)) {
                st.addon.auto_update = cur->auto_update;
                // inspect()'s pins again, against installed.txt as it is now: one of that name installed from
                // elsewhere since the card was made (two first installs, the other applied first) is not replaced.
                if (!same_repository(cur->source, st.addon.source))
                    error = "an add-on named " + cur->name + " is installed already, from " + cur->source;
                else if (cur->key && st.addon.key != cur->key)
                    error = cur->name + " is signed with another key than the one installed: remove it first to "
                                        "trust the new key";
            }
        }
        const bool ok = error.empty() && apply_addon(env_.data_dir, st.addon, &error);
        Changing lock(*this);
        AddonStatus s;
        if (const AddonStatus* r = row(st.addon.name)) s = *r;
        if (ok) {
            s.addon = st.addon;
            const auto installed = read_installed_addons(env_.data_dir);
            if (const auto* current = find_addon(installed, st.addon.name)) s.addon = *current;
            s.installed = true;
            s.state = AddonState::UpToDate;
            s.new_version.clear();
            s.new_caps = 0;
            s.removal_reason.clear();
            s.modified.clear();
            s.error.clear();
            done.push_back(st.addon.name);
            ++status_.serial;
            status_.message = st.addon.name + " " + st.addon.version + " is installed";
            status_.message_error = false;
            std::error_code ec;
            fs::remove(st.package, ec); // (kept until now: a cut-off run unpacks it again instead of downloading)
        } else {
            s.state = AddonState::Failed;
            s.error = error;
            status_.message = st.addon.name + " was not installed: " + error;
            status_.message_error = true;
        }
        ++status_.message_serial;
        if (AddonStatus* r = row(st.addon.name)) *r = s;
        std::erase_if(installing_, [&](const InstalledAddon& a) { return iequal(a.name, st.addon.name); });
    }
    Changing lock(*this);
    installing_.clear(); // (and those passed over: removed, or auto-update switched off)
    return done;
}

AddonsStatus AddonManager::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

std::uint32_t AddonManager::serial() const {
    std::lock_guard lock(mutex_);
    return status_.serial;
}

std::vector<InstalledAddon> AddonManager::installed() const { return read_installed_addons(env_.data_dir); }

// ---------------------------------------------------------------- the lists beside the add-ons

std::vector<ServerAddon> server_addons(const fs::path& profile_dir) {
    std::vector<ServerAddon> out;
    if (profile_dir.empty()) return out;
    const plugin::Rules rules = net::cached_server_rules(profile_dir);
    std::set<std::string> seen;
    const std::string lib = std::string(plugin_extension(update_platform()));
    for (const auto& f : rules.server_files) {
        const std::string_view path = f.path;
        const std::size_t slash = path.find('/');
        if (slash == std::string_view::npos) continue;
        const std::string_view rest = path.substr(slash + 1);
        const std::size_t next = rest.find('/');
        std::string name;
        if (f.kind == plugin::FileKind::Script) {
            if (next != std::string_view::npos) name = std::string(rest.substr(0, next));
            else if (lower(rest).ends_with(".lua")) name = std::string(rest.substr(0, rest.size() - 4));
            if (iequal(name, "config")) name.clear();
        } else {
            const std::string_view file = rest.substr(rest.rfind('/') == std::string_view::npos ? 0 : rest.rfind('/') + 1);
            if (!lib.empty() && lower(file).ends_with(lib)) name = plugin::plugin_name(rel(file));
        }
        const AddonKind kind = f.kind == plugin::FileKind::Script ? AddonKind::Script : AddonKind::Plugin;
        if (name.empty()) continue;
        if (seen.insert(std::string(addon_kind_word(kind)) + ":" + lower(name)).second)
            out.push_back({name, kind,
                           kind == AddonKind::Plugin ? plugin::plugin_consent(profile_dir, f.sha256) : plugin::Consent::Unasked,
                           {}});
        if (kind == AddonKind::Plugin)
            for (auto& a : out)
                if (a.kind == kind && iequal(a.name, name)) a.hashes.push_back(f.sha256);
    }
    std::sort(out.begin(), out.end(), [](const ServerAddon& a, const ServerAddon& b) { return lower(a.name) < lower(b.name); });
    return out;
}

std::vector<ManualAddon> manual_addons(const std::vector<fs::path>& dirs, const std::vector<InstalledAddon>& installed) {
    std::vector<ManualAddon> out;
    std::set<std::string> seen;
    auto add = [&](std::string name, AddonKind kind, const fs::path& path) {
        if (name.empty()) return;
        for (const auto& a : installed)
            if (a.kind == kind && iequal(a.name, name)) return;
        if (seen.insert(std::string(addon_kind_word(kind)) + ":" + lower(name)).second) out.push_back({name, kind, path});
    };
    const std::string lib = std::string(plugin_extension(update_platform()));
    auto is_lib = [&](const fs::path& p) { return !lib.empty() && lower(p.extension().string()) == lib; };
    std::error_code ec;
    for (const auto& d : dirs) {
        std::vector<fs::directory_entry> entries;
        for (const auto& e : fs::directory_iterator(d / "scripts" / "lua", ec)) entries.push_back(e);
        std::sort(entries.begin(), entries.end());
        for (const auto& e : entries) {
            const std::string file = e.path().filename().string();
            if (e.is_regular_file(ec) && lower(e.path().extension().string()) == ".lua")
                add(e.path().stem().string(), AddonKind::Script, e.path());
            else if (e.is_directory(ec) && fs::is_regular_file(e.path() / "init.lua", ec))
                add(file, AddonKind::Script, e.path());
        }
        entries.clear();
        for (const auto& e : fs::directory_iterator(d / "plugins", ec)) entries.push_back(e);
        std::sort(entries.begin(), entries.end());
        for (const auto& e : entries) {
            if (e.is_regular_file(ec) && is_lib(e.path())) {
                add(plugin::plugin_name(e.path()), AddonKind::Plugin, e.path());
            } else if (e.is_directory(ec)) {
                for (const auto& f : fs::directory_iterator(e.path(), ec))
                    if (f.is_regular_file(ec) && is_lib(f.path())) add(plugin::plugin_name(f.path()), AddonKind::Plugin, e.path());
            }
        }
        // The upscaler providers put in upscalers/ by hand or by a build (render/upscaler_provider.h): a folder with
        // a library of its name.
        entries.clear();
        for (const auto& e : fs::directory_iterator(d / "upscalers", ec)) entries.push_back(e);
        std::sort(entries.begin(), entries.end());
        for (const auto& e : entries) {
            const std::string name = e.path().filename().string();
            if (e.is_directory(ec) && !lib.empty() && fs::is_regular_file(e.path() / (name + lib), ec))
                add(name, AddonKind::Upscaler, e.path());
        }
    }
    std::sort(out.begin(), out.end(), [](const ManualAddon& a, const ManualAddon& b) { return lower(a.name) < lower(b.name); });
    return out;
}

} // namespace hailstone::app
