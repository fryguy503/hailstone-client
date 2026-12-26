#pragma once

// The Metal module's compiled pipelines. A pipeline is looked for in the archives of the runs before
// (cache/metal-<key>-<n>.pipelines, archive_name.h); one that is not there is compiled, and added to this run's own
// archive on a queue of low priority that also writes its file. The frame waits for neither.
//
// An archive read from a file is never added to: Metal then may not be able to write it again ("expecting 'fragment'
// stage in pipeline no. '150'", macOS on an M4 Max), and from then on nothing new would be kept.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace hailstone::render::metal {

// A pipeline state that Metal's own threads may still be compiling.
struct LateState {
    std::mutex mutex;
    std::condition_variable done;
    bool ready = false;
    id<MTLRenderPipelineState> state = nil;
};

class PipelineStore {
public:
    // `name` (archive_name) empty: nothing is kept between runs.
    PipelineStore(id<MTLDevice> gpu, const std::filesystem::path& folder, const std::string& name);
    // Waits for the compilers. Gives up what the archive does not hold yet and writes the rest: the next run goes on.
    ~PipelineStore();
    PipelineStore(const PipelineStore&) = delete;
    PipelineStore& operator=(const PipelineStore&) = delete;

    // Made before returning; nil when it cannot be, the log says why (`name`: the vertex function's, or the kernel's).
    id<MTLRenderPipelineState> render(MTLRenderPipelineDescriptor* desc, const char* name);
    id<MTLComputePipelineState> compute(id<MTLFunction> kernel, const char* name);
    // The same, but a pipeline the archive does not have is compiled while the caller goes on.
    void render_later(MTLRenderPipelineDescriptor* desc, const char* name, std::shared_ptr<LateState> out);

private:
    struct Archive;
    id<MTLDevice> gpu_ = nil;
    dispatch_group_t compiling_ = nil; // render_later's under way
    NSArray<id<MTLBinaryArchive>>* loaded_ = nil; // of the runs before; only ever read, so any thread may
    std::shared_ptr<Archive> kept_;               // the one being added to; null: nothing is kept
};

} // namespace hailstone::render::metal
