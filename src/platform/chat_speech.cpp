#include "platform/chat_speech.h"

#include "platform/thread_name.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sapi.h>
#include <wrl/client.h>
#elif defined(__APPLE__)
#import <AVFoundation/AVFoundation.h>
#include <dispatch/dispatch.h>

// One delegate per utterance. The speech worker observes the flag, the delegate may run on another thread.
@interface HailstoneChatSpeechLine : NSObject <AVSpeechSynthesizerDelegate> {
@public
    std::atomic<bool> finished;
}
@end

@implementation HailstoneChatSpeechLine
- (void)speechSynthesizer:(AVSpeechSynthesizer*)speaker didFinishSpeechUtterance:(AVSpeechUtterance*)utterance {
    finished = true;
}
- (void)speechSynthesizer:(AVSpeechSynthesizer*)speaker didCancelSpeechUtterance:(AVSpeechUtterance*)utterance {
    finished = true;
}
@end

#elif defined(__EMSCRIPTEN__)
#include <cstdlib>
#include <sstream>
#include <emscripten/em_asm.h>
#include <emscripten/em_js.h>
EM_JS_DEPS(hailstone_chat_speech, "$stringToNewUTF8,$UTF8ToString");
#elif defined(__linux__)
#include "platform/helper_process.h"
#include <array>
#include <span>
#include <sstream>
#endif

namespace hailstone::platform {

namespace {

using namespace std::chrono_literals;

#if defined(_WIN32)

using Microsoft::WRL::ComPtr;

struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

struct LocalSpeech final : ChatSpeech::Driver {
    Apartment com;
    ComPtr<ISpVoice> speaker;
    std::vector<ComPtr<ISpObjectToken>> tokens;

    std::vector<std::string> voices() override {
        ComPtr<ISpObjectTokenCategory> category;
        ComPtr<IEnumSpObjectTokens> list;
        if (FAILED(com.result) ||
            FAILED(CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(speaker.GetAddressOf()))) ||
            FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(category.GetAddressOf()))) ||
            FAILED(category->SetId(SPCAT_VOICES, FALSE)) ||
            FAILED(category->EnumTokens(nullptr, nullptr, list.GetAddressOf()))) return {};
        std::vector<std::string> labels;
        ComPtr<ISpObjectToken> token;
        while (list->Next(1, token.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
            wchar_t* name = nullptr;
            if (FAILED(token->GetStringValue(nullptr, &name)) || !name) continue;
            int size = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
            if (size > 1) {
                std::string label(static_cast<std::size_t>(size), '\0');
                WideCharToMultiByte(CP_UTF8, 0, name, -1, label.data(), size, nullptr, nullptr);
                label.pop_back();
                labels.push_back(std::move(label));
                tokens.push_back(token);
            }
            CoTaskMemFree(name);
        }
        return labels;
    }

    void play(const std::string& text, int voice, int speed, int volume, const std::atomic<bool>& cancelled) override {
        const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
        if (size <= 1) return;
        std::wstring line(static_cast<std::size_t>(size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, line.data(), size);
        // SAPI has engine-dependent rate steps, not words per minute. Centre them on the normal rate (0).
        const long rate = std::lround(5.0 * std::log2(speed / 100.0));
        if (FAILED(speaker->SetVoice(tokens[static_cast<std::size_t>(voice)].Get())) ||
            FAILED(speaker->SetRate(rate)) || FAILED(speaker->SetVolume(static_cast<USHORT>(volume))) ||
            cancelled || FAILED(speaker->Speak(line.c_str(), SPF_ASYNC | SPF_IS_NOT_XML, nullptr))) return;
        while (!cancelled && speaker->WaitUntilDone(20) == S_FALSE) {}
        if (cancelled) speaker->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
    }
};

#elif defined(__APPLE__)

struct LocalSpeech final : ChatSpeech::Driver {
    NSArray<AVSpeechSynthesisVoice*>* installed = nil;

    std::vector<std::string> voices() override {
        @autoreleasepool {
            installed = [AVSpeechSynthesisVoice speechVoices];
            std::vector<std::string> labels;
            for (AVSpeechSynthesisVoice* voice in installed)
                labels.emplace_back(std::string(voice.name.UTF8String) + " (" + voice.language.UTF8String + ")");
            return labels;
        }
    }

    void play(const std::string& text, int voice, int speed, int volume, const std::atomic<bool>& cancelled) override {
        @autoreleasepool {
            NSString* line = [NSString stringWithUTF8String:text.c_str()];
            if (!line || cancelled) return;
            AVSpeechUtterance* phrase = [AVSpeechUtterance speechUtteranceWithString:line];
            phrase.voice = installed[static_cast<NSUInteger>(voice)];
            phrase.rate = std::clamp(AVSpeechUtteranceDefaultSpeechRate * static_cast<float>(speed) / 100.f,
                                     AVSpeechUtteranceMinimumSpeechRate, AVSpeechUtteranceMaximumSpeechRate);
            phrase.volume = static_cast<float>(volume) / 100.f;
            // isSpeaking can still be false after enqueue. Give each line its own synthesizer so a delayed
            // callback from a stopped line cannot complete its successor. AVFoundation holds its delegate weakly.
            AVSpeechSynthesizer* speaker = [[AVSpeechSynthesizer alloc] init];
            if (!speaker || cancelled) return;
            HailstoneChatSpeechLine* state = [[HailstoneChatSpeechLine alloc] init];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (state->finished) return; // Stop may have arrived before this block ran.
                speaker.delegate = state;
                [speaker speakUtterance:phrase];
            });
            // Unspoken lines receive no didCancel. Never wait for the main thread here: it joins this worker
            // at shutdown. The blocks own their objects and run in order, including before the next start.
            const bool stop = wait_for_finish(state->finished, cancelled);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (speaker.delegate != state) return;
                speaker.delegate = nil;
                if (stop) [speaker stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
            });
        }
    }
};

#elif defined(__EMSCRIPTEN__)

struct LocalSpeech final : ChatSpeech::Driver {
    std::vector<std::string> labels;

    std::vector<std::string> voices() override {
        auto* names = static_cast<char*>(MAIN_THREAD_EM_ASM_PTR({
            if (!window.speechSynthesis || !window.SpeechSynthesisUtterance) return 0;
            const voices = window.speechSynthesis.getVoices().filter(v => v.localService);
            return stringToNewUTF8(voices.map(v => v.name + ' (' + v.lang + ')').join('\n'));
        }));
        if (!names) return {};
        std::istringstream stream(names);
        std::free(names);
        for (std::string label; std::getline(stream, label);) labels.push_back(std::move(label));
        return labels;
    }

    void play(const std::string& text, int voice, int speed, int volume, const std::atomic<bool>& cancelled) override {
        // The page's list can change while playing. Resolve the saved label again and never fall back
        // to a browser-selected remote service. Only the speech worker waits for the page's replies.
        const auto& label = labels[static_cast<std::size_t>(voice)];
        if (cancelled || !MAIN_THREAD_EM_ASM_INT({
            const synth = window.speechSynthesis;
            const label = UTF8ToString($1);
            const voice = synth.getVoices().find(v => v.localService && v.name + ' (' + v.lang + ')' === label);
            if (!voice) return 0;
            const line = new SpeechSynthesisUtterance(UTF8ToString($0));
            line.voice = voice;
            line.lang = voice.lang;
            line.rate = $2 / 100;
            line.volume = $3 / 100;
            try { synth.speak(line); return 1; } catch (err) { return 0; }
        }, text.c_str(), label.c_str(), speed, volume)) return;
        while (!cancelled && MAIN_THREAD_EM_ASM_INT({
            return window.speechSynthesis.speaking || window.speechSynthesis.pending;
        })) std::this_thread::sleep_for(30ms);
        if (cancelled) MAIN_THREAD_EM_ASM({ window.speechSynthesis.cancel(); });
    }
};

#elif defined(__linux__)

struct LocalSpeech final : ChatSpeech::Driver {
    std::string program;
    std::vector<std::string> languages;

    std::vector<std::string> voices() override {
        for (const char* path : {"/usr/bin/espeak-ng", "/usr/bin/espeak"}) {
            HelperProcess probe;
            std::string error;
            if (!probe.start({path, "--voices"}, error)) continue;
            std::array<std::byte, 4096> bytes;
            std::string output;
            const auto until = std::chrono::steady_clock::now() + 2s;
            while (output.size() < 65536 && std::chrono::steady_clock::now() < until) {
                if (auto n = probe.read(bytes)) output.append(reinterpret_cast<const char*>(bytes.data()), n);
                else if (!probe.running()) break;
                else std::this_thread::sleep_for(10ms);
            }
            if (probe.running() || probe.exit_code() != 0) continue;
            program = path;
            std::vector<std::string> labels{"eSpeak (default)"};
            languages.emplace_back();
            // The first four columns of --voices are priority, language, age/gender and voice name.
            std::istringstream rows(output);
            for (std::string row; std::getline(rows, row);) {
                std::istringstream fields(row);
                int priority;
                std::string lang, age, name;
                if (!(fields >> priority >> lang >> age >> name) ||
                    lang.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != std::string::npos)
                    continue;
                if (std::find(languages.begin(), languages.end(), lang) != languages.end()) continue;
                languages.push_back(lang);
                std::replace(name.begin(), name.end(), '_', ' ');
                labels.push_back(name + " (" + lang + ")");
            }
            return labels;
        }
        return {};
    }

    void play(const std::string& text, int voice, int speed, int volume, const std::atomic<bool>& cancelled) override {
        std::vector<std::string> args{program, "--stdin", "-b", "1", "-s", std::to_string(175 * speed / 100),
                                      "-a", std::to_string(volume)};
        if (voice > 0) {
            args.push_back("-v");
            args.push_back(languages[static_cast<std::size_t>(voice)]);
        }
        // Only the switches go on the command line. SDL pipes handle a closed reader, and stop(false)
        // closes stdin after this one short line. The helper's destructor kills and reaps it on cancellation.
        HelperProcess process;
        std::string error;
        if (cancelled || !process.start(args, error)) return;
        process.write(std::as_bytes(std::span(text)));
        process.stop(false);
        while (!cancelled && !process.wait_exit(20)) {}
    }
};

#else

struct LocalSpeech final : ChatSpeech::Driver {
    std::vector<std::string> voices() override { return {}; }
    void play(const std::string&, int, int, int, const std::atomic<bool>&) override {}
};

#endif

} // namespace

bool ChatSpeech::Driver::wait_for_finish(std::atomic<bool>& finished, const std::atomic<bool>& cancelled) {
    while (!finished && !cancelled) std::this_thread::sleep_for(20ms);
    return !finished.exchange(true);
}

struct ChatSpeech::Impl {
    struct Line {
        std::string text;
        int voice, speed, volume;
    };

    Factory factory;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Line> queue;
    std::vector<std::string> names;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> discovering{false};
    bool closing = false;
    std::thread worker;

    explicit Impl(Factory make) : factory(std::move(make)) {}

    void run() {
        name_thread("Chat speech");
        auto driver = factory();
        if (!driver) {
            discovering = false;
            return;
        }
        auto found = driver->voices();
        std::unique_lock lock(mutex);
#if defined(__EMSCRIPTEN__)
        // Browsers often finish listing voices after the first getVoices() call.
        for (int retry = 0; found.empty() && !closing && retry < 20; ++retry) {
            if (wake.wait_for(lock, 100ms, [this] { return closing; })) return;
            lock.unlock();
            found = driver->voices();
            lock.lock();
        }
#endif
        names = std::move(found);
        discovering = false;
        while (!closing) {
            wake.wait(lock, [this] { return closing || !queue.empty(); });
            if (closing) break;
            Line next = std::move(queue.front());
            queue.pop_front();
            if (names.empty()) continue;
            if (next.voice < 0 || static_cast<std::size_t>(next.voice) >= names.size()) next.voice = 0;
            cancelled = false;
            lock.unlock();
            driver->play(next.text, next.voice, next.speed, next.volume, cancelled);
            lock.lock();
        }
    }
};

ChatSpeech::ChatSpeech() : ChatSpeech([] { return std::make_unique<LocalSpeech>(); }) {}
ChatSpeech::ChatSpeech(Factory factory) : impl_(std::make_unique<Impl>(std::move(factory))) {}

ChatSpeech::~ChatSpeech() {
    if (!impl_->worker.joinable()) return;
    {
        std::lock_guard lock(impl_->mutex);
        impl_->closing = true;
        impl_->cancelled = true;
    }
    impl_->wake.notify_one();
    impl_->worker.join();
}

void ChatSpeech::start() {
    if (impl_->worker.joinable() || !impl_->factory) return;
    impl_->discovering = true;
    try {
        impl_->worker = std::thread([this] { impl_->run(); });
    } catch (const std::system_error&) {
        impl_->discovering = false;
        impl_->factory = {}; // No worker available. Avoid retrying on every frame of Options.
    }
}

const std::vector<std::string>& ChatSpeech::voices() const {
    // Never return a reference to the vector the worker will populate during discovery.
    static const std::vector<std::string> empty;
    return available() ? impl_->names : empty;
}

bool ChatSpeech::discovering() const { return impl_->discovering; }

bool ChatSpeech::available() const {
    std::lock_guard lock(impl_->mutex);
    return !impl_->names.empty();
}

void ChatSpeech::speak(std::string text, int voice, int speed, int volume) {
    if (text.empty() || volume <= 0) return;
    // A chat line is untrusted plain text. Neutralise control bytes, SSML and eSpeak's [[phoneme]] syntax.
    // Limit the queue in bytes as well as messages, preserving the last complete UTF-8 character.
    if (text.size() > 1024) {
        std::size_t end = 1024;
        while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
        text.resize(end);
    }
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 32 || c == 127 || c == '<' || c == '>' || c == '[' || c == ']') c = ' ';
    }
    if (text.find_first_not_of(' ') == std::string::npos) return;
    start();
    if (!impl_->worker.joinable()) return;
    {
        std::lock_guard lock(impl_->mutex);
        // In a burst favour new instructions over an old backlog.
        if (impl_->queue.size() >= 8) impl_->queue.pop_front();
        impl_->queue.push_back({std::move(text), voice, std::clamp(speed, 50, 200), std::min(volume, 100)});
    }
    impl_->wake.notify_one();
}

void ChatSpeech::stop() {
    std::lock_guard lock(impl_->mutex);
    impl_->cancelled = true;
    impl_->queue.clear();
}

} // namespace hailstone::platform
