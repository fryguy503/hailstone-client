#include "assets/models_ahead.h"

#include <algorithm>
#include <charconv>
#include <exception>
#include <utility>

#include "assets/character.h"
#include "core/log.h"
#include "core/zone_name.h"
#include "platform/crash_log.h"
#include "platform/thread_name.h"

namespace hailstone::assets {

namespace {

constexpr std::string_view kFirstLine = "models 1"; // the format's number

// A plain file name everywhere (core/zone_name.h's rule), of a model code's length.
bool is_model_code(std::string_view code) {
    return code.size() <= kModelCodeLength && is_zone_short_name(code);
}

} // namespace

std::vector<ListedModel> parse_model_list(std::string_view text) {
    std::vector<ListedModel> out;
    if (text.size() > kModelListBytes) return out;
    bool first = true;
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        if (end == std::string_view::npos) return {}; // cut off
        const std::string_view line = text.substr(0, end);
        text.remove_prefix(end + 1);
        if (std::exchange(first, false)) {
            if (line != kFirstLine) return {};
            continue;
        }
        const std::size_t space = line.find(' ');
        if (space == std::string_view::npos || !is_model_code(line.substr(0, space))) return {};
        ListedModel m{std::string(line.substr(0, space))};
        const char* const last = line.data() + line.size();
        const auto [ptr, error] = std::from_chars(line.data() + space + 1, last, m.visits_ago);
        if (error != std::errc{} || ptr != last || m.visits_ago < 0 || m.visits_ago >= kModelListVisits) return {};
        if (out.size() == kModelListMost) return {};
        out.push_back(std::move(m));
    }
    return out;
}

std::string model_list_text(const std::vector<ListedModel>& list) {
    std::string out(kFirstLine);
    out += '\n';
    for (const auto& m : list) out += m.code + ' ' + std::to_string(m.visits_ago) + '\n';
    return out;
}

std::vector<ListedModel> next_model_list(const std::vector<ListedModel>& last, const std::vector<std::string>& worn) {
    std::vector<ListedModel> out;
    const auto listed = [&](const std::string& code) {
        return std::ranges::find(out, code, &ListedModel::code) != out.end();
    };
    for (const auto& code : worn)
        if (is_model_code(code) && !listed(code)) out.push_back({code, 0});
    for (const auto& m : last)
        if (m.visits_ago + 1 < kModelListVisits && !listed(m.code)) out.push_back({m.code, m.visits_ago + 1});
    // By code within a visit, so the same visit writes the same file.
    std::ranges::sort(out, [](const ListedModel& a, const ListedModel& b) {
        return a.visits_ago != b.visits_ago ? a.visits_ago < b.visits_ago : a.code < b.code;
    });
    if (out.size() > kModelListMost) out.resize(kModelListMost);
    return out;
}

void ModelsAhead::start(std::shared_ptr<const CharacterLibrary> library, std::vector<std::string> codes) {
    stop();
    if (!library || codes.empty()) return;
    stopping_.store(false, std::memory_order_relaxed);
    thread_ = std::thread([this, library = std::move(library), codes = std::move(codes)] {
        const platform::CrashStack crash_stack; // a report even when the stack runs out
        platform::name_thread("models ahead");
        for (const auto& code : codes) {
            held_.wait(true);
            if (stopping_.load(std::memory_order_relaxed)) return;
            try {
                library->build_ahead(code);
            } catch (const std::exception& e) {
                log::warn("character model {} ahead: {}", code, e.what()); // built when a spawn asks, as ever
            }
        }
    });
}

void ModelsAhead::stop() {
    request_stop();
    if (!thread_.joinable()) return;
    release(); // a held builder ends too
    finish();
}

void ModelsAhead::release() {
    held_.store(false);
    held_.notify_all();
}

void ModelsAhead::finish() {
    if (thread_.joinable()) thread_.join();
}

} // namespace hailstone::assets
