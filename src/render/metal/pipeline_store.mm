#include "render/metal/pipeline_store.h"

#include <atomic>
#include <chrono>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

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
    // A pipeline to keep: one of the two.
    struct Kept {
        MTLRenderPipelineDescriptor* render = nil;
        MTLComputePipelineDescriptor* compute = nil;
    };
    id<MTLDevice> gpu = nil;
    std::filesystem::path folder;
    std::string name;
    int part = 0; // the file this run writes
    dispatch_queue_t queue = nil;
    std::atomic<int> waiting{0};
    std::atomic_bool closing{false};
    // The queue's own from here on.
    id<MTLBinaryArchive> archive = nil;
    bool broken = false;
    std::vector<Kept> written, added; // in the file, and since
    int refused = 0; // saves that wrote nothing at all, one after the other
    Clock::time_point saved{};

    std::filesystem::path file() const { return folder / archive_part(name, part); }

    static bool add(id<MTLBinaryArchive> to, const Kept& pipeline, NSError** error) {
        return pipeline.render ? [to addRenderPipelineFunctionsWithDescriptor:pipeline.render error:error]
                               : [to addComputePipelineFunctionsWithDescriptor:pipeline.compute error:error];
    }

    id<MTLBinaryArchive> archive_of(const std::vector<Kept>& pipelines) const {
        auto made = open_archive(gpu, {}, nil);
        for (const Kept& pipeline : pipelines) add(made, pipeline, nil);
        return made;
    }

    // `from` beside the file; the file itself is still the last good one.
    std::filesystem::path beside() const {
        auto path = file();
        path += ".part";
        return path;
    }
    bool write(id<MTLBinaryArchive> from, NSError** error) const {
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (from && [from serializeToURL:url_of(beside()) error:error]) return true;
        std::filesystem::remove(beside(), ec);
        return false;
    }

    void save() {
        if (added.empty() || !archive || broken) return;
        saved = Clock::now();
        NSError* error = nil;
        if (!write(archive, &error) && !write_without_faulty(error)) return;
        std::error_code ec;
        std::filesystem::rename(beside(), file(), ec);
        if (ec) log::warn("Metal: cannot write {}: {}", path_utf8(file()), ec.message());
        else log::info("Metal: {} compiled pipelines added to {}", added.size(), path_utf8(file().filename()));
        written.insert(written.end(), added.begin(), added.end());
        added.clear();
    }

    // After `error`: finds the pipelines it is about, leaves them out and writes the others.
    bool write_without_faulty(NSError* error) {
        const std::string why = text_of(error);
        archive = nil; // whatever is wrong with it stays in it
        if (closing.load()) { // the player waits; the file is as the last save left it
            log::warn("Metal: {} compiled pipelines are not kept: {}", added.size(), why);
            return false;
        }
        const auto from = Clock::now();
        const std::size_t before = added.size();
        added = writable(added, [&](const std::vector<Kept>& some) {
            @autoreleasepool { return !closing.load() && write(archive_of(some), nil); }
        });
        if (closing.load()) return false;
        auto all = written;
        all.insert(all.end(), added.begin(), added.end());
        archive = archive_of(all);
        bool done = !added.empty() && write(archive, nil);
        if (!done && !added.empty() && !written.empty() && part < kMaxArchives) {
            // Each would go without the other: the new ones into a file of their own.
            ++part;
            written.clear();
            archive = archive_of(added);
            done = write(archive, nil);
        }
        log::warn("Metal: {} of {} compiled pipelines cannot be kept ({:.0f} ms to find them): {}",
                  done ? before - added.size() : before, before,
                  std::chrono::duration<double, std::milli>(Clock::now() - from).count(), why);
        refused = done ? 0 : refused + 1;
        if (!done) {
            added.clear();
            broken = refused >= 3;
            archive = broken ? nil : archive_of(written);
        }
        return done;
    }

    static void post(const std::shared_ptr<Archive>& self, Kept pipeline) {
        self->waiting.fetch_add(1);
        const auto held = self;
        dispatch_async(self->queue, ^{
            const bool last = held->waiting.fetch_sub(1) == 1;
            if (held->closing.load() || held->broken) return;
            @autoreleasepool {
                NSError* error = nil;
                if (!held->archive) held->archive = open_archive(held->gpu, {}, &error);
                if (!held->archive) {
                    held->broken = true;
                    log::warn("Metal: compiled pipelines are not kept: {}", text_of(error));
                    return;
                }
                if (add(held->archive, pipeline, &error)) held->added.push_back(pipeline);
                // One pipeline the archive cannot hold; the others may still go in.
                else log::debug("Metal: a pipeline was not kept: {}", text_of(error));
                // The file is written whole each time: not after every pipeline of a zone's.
                if (last && Clock::now() - held->saved > std::chrono::seconds(10)) held->save();
            }
        });
    }
};

PipelineStore::PipelineStore(id<MTLDevice> gpu, const std::filesystem::path& folder, const std::string& name)
    : gpu_(gpu), compiling_(dispatch_group_create()) {
    if (@available(macOS 13.3, *)) gpu.shouldMaximizeConcurrentCompilation = YES;
    if (name.empty()) return;
    std::error_code ec;
    auto parts = archive_parts(folder, name);
    if (parts.size() >= static_cast<std::size_t>(kMaxArchives)) {
        log::info("Metal: the compiled pipelines are gathered again: {} files", parts.size());
        for (const int part : parts) std::filesystem::remove(folder / archive_part(name, part), ec);
        parts.clear();
    }
    auto loaded = [NSMutableArray<id<MTLBinaryArchive>> new];
    std::uintmax_t bytes = 0;
    int free = 1; // the first number without a file
    for (const int part : parts) {
        const auto file = folder / archive_part(name, part);
        NSError* error = nil;
        if (auto archive = open_archive(gpu, file, &error)) {
            [loaded addObject:archive];
            if (const auto size = std::filesystem::file_size(file, ec); !ec) bytes += size;
            if (part == free) ++free;
        } else {
            log::warn("Metal: {} cannot be used and is made again: {}", path_utf8(file.filename()), text_of(error));
            std::filesystem::remove(file, ec);
        }
    }
    if (loaded.count) {
        loaded_ = loaded;
        log::info("Metal: compiled pipelines from {} files of {} ({} KiB)", static_cast<std::size_t>(loaded.count),
                  name, bytes / 1024);
    }
    for (const auto& other : other_archives(folder, name)) std::filesystem::remove(other, ec);
    kept_ = std::make_shared<Archive>();
    kept_->gpu = gpu;
    kept_->folder = folder;
    kept_->name = name;
    kept_->part = free;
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
        desc.binaryArchives = loaded_;
        auto found = [gpu_ newRenderPipelineStateWithDescriptor:desc
                                                        options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                     reflection:nil
                                                          error:nil];
        desc.binaryArchives = nil;
        if (found) return found;
    }
    NSError* error = nil;
    auto state = [gpu_ newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!state && desc.supportIndirectCommandBuffers) {
        log::warn("Metal {} cannot use zone ICB ({}), retrying with ordinary draws", name, text_of(error));
        desc.supportIndirectCommandBuffers = NO;
        return render(desc, name);
    }
    if (!state) log_failure(name, error);
    else if (kept_) Archive::post(kept_, {.render = [desc copy]});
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
        desc.binaryArchives = loaded_;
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
        else if (archive) Archive::post(archive, {.render = own});
        finish(out, state);
        dispatch_group_leave(compiling);
    }];
}

id<MTLComputePipelineState> PipelineStore::compute(id<MTLFunction> kernel, const char* name) {
    auto desc = [MTLComputePipelineDescriptor new];
    desc.computeFunction = kernel;
    if (loaded_) {
        desc.binaryArchives = loaded_;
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
    else if (kept_) Archive::post(kept_, {.compute = desc});
    return state;
}

} // namespace hailstone::render::metal
