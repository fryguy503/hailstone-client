#include "render/metal/pipeline_store.h"

#include <atomic>
#include <chrono>
#include <string>
#include <system_error>
#include <utility>

#include "core/log.h"
#include "core/path_utf8.h"
#include "render/metal/archive_name.h"

namespace hailstone::render::metal {
namespace {

NSURL* url_of(const std::filesystem::path& path) {
    return [NSURL fileURLWithPath:[NSString stringWithUTF8String:path_utf8(path).c_str()]];
}

id<MTLBinaryArchive> open_archive(id<MTLDevice> gpu, const std::filesystem::path& file, NSError** error) {
    auto desc = [MTLBinaryArchiveDescriptor new];
    if (!file.empty()) desc.url = url_of(file);
    return [gpu newBinaryArchiveWithDescriptor:desc error:error];
}

const char* text_of(NSError* error) { return error ? error.localizedDescription.UTF8String : "no reason given"; }

void log_failure(const char* name, NSError* error) { log::error("Metal pipeline {}: {}", name, text_of(error)); }

} // namespace

// What the queue works on. Its jobs hold it, so it outlives the store that posted them.
struct PipelineStore::Archive {
    using Clock = std::chrono::steady_clock;
    id<MTLDevice> gpu = nil;
    std::filesystem::path file;
    dispatch_queue_t queue = nil;
    std::atomic<int> waiting{0};
    std::atomic_bool closing{false};
    // The queue's own from here on.
    id<MTLBinaryArchive> archive = nil;
    bool broken = false;
    int added = 0, unsaved = 0;
    Clock::time_point saved{};

    bool open() {
        if (archive || broken) return archive != nil;
        std::error_code ec;
        NSError* error = nil;
        if (std::filesystem::exists(file, ec)) archive = open_archive(gpu, file, &error);
        if (!archive) archive = open_archive(gpu, {}, &error);
        if (!archive) {
            broken = true;
            log::warn("Metal: compiled pipelines are not kept: {}", text_of(error));
        }
        return archive != nil;
    }

    void save() {
        if (!unsaved || !archive) return;
        // Beside the file, then over it: a client closed half way leaves the last good one.
        auto part = file;
        part += ".part";
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        NSError* error = nil;
        if (![archive serializeToURL:url_of(part) error:&error]) {
            broken = true;
            log::warn("Metal: cannot write {}: {}", path_utf8(file), text_of(error));
            std::filesystem::remove(part, ec);
            return;
        }
        std::filesystem::rename(part, file, ec);
        if (ec) log::warn("Metal: cannot write {}: {}", path_utf8(file), ec.message());
        else log::info("Metal: {} compiled pipelines added to {}", unsaved, path_utf8(file.filename()));
        unsaved = 0;
        saved = Clock::now();
    }

    // `add` puts one pipeline into the archive.
    template <class Add>
    static void post(const std::shared_ptr<Archive>& self, Add add) {
        self->waiting.fetch_add(1);
        const auto held = self;
        dispatch_async(self->queue, ^{
            const bool last = held->waiting.fetch_sub(1) == 1;
            if (held->closing.load() || held->broken) return;
            @autoreleasepool {
                if (!held->open()) return;
                NSError* error = nil;
                if (add(held->archive, &error)) {
                    ++held->added;
                    ++held->unsaved;
                } else {
                    // One pipeline the archive cannot hold; the others may still go in.
                    log::debug("Metal: a pipeline was not kept: {}", text_of(error));
                }
                // The file is written whole each time: not after every pipeline of a zone's.
                if (last && Clock::now() - held->saved > std::chrono::seconds(10)) held->save();
            }
        });
    }
};

PipelineStore::PipelineStore(id<MTLDevice> gpu, std::filesystem::path file)
    : gpu_(gpu), compiling_(dispatch_group_create()) {
    if (@available(macOS 13.3, *)) gpu.shouldMaximizeConcurrentCompilation = YES;
    if (file.empty()) return;
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        NSError* error = nil;
        loaded_ = open_archive(gpu, file, &error);
        if (loaded_) {
            log::info("Metal: compiled pipelines from {} ({} KiB)", path_utf8(file.filename()),
                      std::filesystem::file_size(file, ec) / 1024);
        } else {
            log::warn("Metal: {} cannot be used and is made again: {}", path_utf8(file.filename()), text_of(error));
            std::filesystem::remove(file, ec);
        }
    }
    for (const auto& other : other_archives(file.parent_path(), path_utf8(file.filename())))
        std::filesystem::remove(other, ec);
    kept_ = std::make_shared<Archive>();
    kept_->gpu = gpu;
    kept_->file = std::move(file);
    kept_->queue = dispatch_queue_create(
        "hailstone.pipelines", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
}

PipelineStore::~PipelineStore() {
    if (kept_) kept_->closing = true;
    dispatch_group_wait(compiling_, DISPATCH_TIME_FOREVER);
    if (!kept_) return;
    auto* const kept = kept_.get();
    dispatch_sync(kept->queue, ^{
        @autoreleasepool { kept->save(); }
    });
}

id<MTLRenderPipelineState> PipelineStore::render(MTLRenderPipelineDescriptor* desc, const char* name) {
    if (loaded_) {
        desc.binaryArchives = @[ loaded_ ];
        auto found = [gpu_ newRenderPipelineStateWithDescriptor:desc
                                                        options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                     reflection:nil
                                                          error:nil];
        desc.binaryArchives = nil;
        if (found) return found;
    }
    NSError* error = nil;
    auto state = [gpu_ newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!state) log_failure(name, error);
    else if (kept_) {
        MTLRenderPipelineDescriptor* kept = [desc copy];
        Archive::post(kept_, [kept](id<MTLBinaryArchive> archive, NSError** why) {
            return bool([archive addRenderPipelineFunctionsWithDescriptor:kept error:why]);
        });
    }
    return state;
}

void PipelineStore::render_later(MTLRenderPipelineDescriptor* desc, const char* name, std::shared_ptr<LateState> out) {
    const auto finish = [](const std::shared_ptr<LateState>& to, id<MTLRenderPipelineState> state) {
        {
            std::lock_guard lock(to->mutex);
            to->state = state;
            to->ready = true;
        }
        to->done.notify_all();
    };
    if (loaded_) {
        desc.binaryArchives = @[ loaded_ ];
        auto found = [gpu_ newRenderPipelineStateWithDescriptor:desc
                                                        options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                     reflection:nil
                                                          error:nil];
        desc.binaryArchives = nil;
        if (found) return finish(out, found);
    }
    MTLRenderPipelineDescriptor* own = [desc copy]; // the caller goes on to change its own
    const auto archive = kept_;
    const auto compiling = compiling_;
    dispatch_group_enter(compiling);
    [gpu_ newRenderPipelineStateWithDescriptor:own
                             completionHandler:^(id<MTLRenderPipelineState> state, NSError* error) {
        if (!state) log_failure(name, error);
        else if (archive)
            Archive::post(archive, [own](id<MTLBinaryArchive> into, NSError** why) {
                return bool([into addRenderPipelineFunctionsWithDescriptor:own error:why]);
            });
        finish(out, state);
        dispatch_group_leave(compiling);
    }];
}

id<MTLComputePipelineState> PipelineStore::compute(id<MTLFunction> kernel, const char* name) {
    auto desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = kernel;
    if (loaded_) {
        desc.binaryArchives = @[ loaded_ ];
        auto found = [gpu_ newComputePipelineStateWithDescriptor:desc
                                                         options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                      reflection:nil
                                                           error:nil];
        desc.binaryArchives = nil;
        if (found) return found;
    }
    NSError* error = nil;
    auto state = [gpu_ newComputePipelineStateWithDescriptor:desc
                                                     options:MTLPipelineOptionNone
                                                  reflection:nil
                                                       error:&error];
    if (!state) log_failure(name, error);
    else if (kept_)
        Archive::post(kept_, [desc](id<MTLBinaryArchive> archive, NSError** why) {
            return bool([archive addComputePipelineFunctionsWithDescriptor:desc error:why]);
        });
    return state;
}

} // namespace hailstone::render::metal
