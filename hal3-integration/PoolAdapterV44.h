#include "StillRequestMetadata.h"
#include "FrontVideoScope.h"
#include "Hd60Scope.h"
#include "FullHd60Session.h"
#include "PhotoCdsScope.h"
#pragma once
// Opt-in bridge prototype, still API 3.0. One configuration per open.
// No provider enablement until reconfigure, flush and imported handles are audited.
#include "PoolCopyV44.h"
#include "UhdVideoJpeg.h"
#include "AdvertisedStreamV67.h"
#include "NativeControlAuditV68.h"
#include "RequestSettingsAuditV70.h"
#include "TemplateDefaultsV54.h"
#include "ResultMetadataV56.h"
#include <condition_variable>
#include <atomic>
#include <cstdio>
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include <poll.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <sys/system_properties.h>
#include <cutils/trace.h>
#include <unistd.h>
#include <cerrno>
#include <chrono>
#include <cstdlib>

namespace quark_pool_v44 {
struct Context;
struct Output {
    camera3_stream_t* stream=nullptr;
    buffer_handle_t external=nullptr;
    unsigned slot=0;
    bool queued=false;
    android::sp<android::GraphicBuffer> imported;
    bool completed=false,error_notified=false;
    camera3_stream_t* video_source = nullptr;
    int jpeg_quality = 90;
    int jpeg_orientation = 0;
    camera3_stream_t* pool_stream() const { return video_source ? video_source : stream; }
};
struct Hd60PreviewPair {
    int encoder = -1;
    int preview = -1;
};
struct Frame { Hd60PreviewPair hd60; bool meter_fullhd60_luma = false; uint32_t number=0; unsigned remaining=0; std::vector<Output> outputs; std::atomic<bool> request_failed{false}; std::chrono::steady_clock::time_point submitted,native_started{},native_returned{}; bool native_started_valid=false,native_returned_valid=false; unsigned result_callbacks=0,callbacks_during_native=0; };
struct Pool;
struct Job {
    std::shared_ptr<Frame> frame;
    unsigned output=0;
    int fence=-1;
    bool good=false;
    bool return_client_only=false;
    bool source_released=false;
    std::shared_ptr<quark_uhd_jpeg::Pixels> pixels;
    Pool* preview_pool = nullptr;
    unsigned preview_output = 0;
};
struct Pool {
    camera3_stream_t* stream=nullptr;
    camera3_stream_t* backend_stream=nullptr;
    unsigned width=0,height=0;int format=0;void* channel=nullptr;
    std::vector<android::sp<android::GraphicBuffer>> buffers;
    std::vector<buffer_handle_t> handles;
    std::vector<buffer_handle_t*> pointers;
    std::vector<bool> busy;
    std::deque<Job> jobs;
    std::map<unsigned,uint32_t> quarantined;
    std::thread worker;
    uint64_t import_ns=0,copy_ns=0;
    unsigned imports=0,copies=0;
};
struct Proxy { camera3_callback_ops_t ops{}; Context* owner=nullptr; };
struct Context {
    camera3_device_t* device=nullptr;
    camera3_device_t* backend=nullptr;
    bool facade=false,needs_settings=false;
    uint32_t backend_first_frame=0;
    bool front_facing = false;
    quark_front_scope::Signal front_sensor_timing;
    quark_hd60::Scope hd60_scope;
    unsigned high_rate_operation_mode = 0;
    quark_fhd60::ExposureSession fhd60_sensor;
    quark_fullhd60_ae::Exposure fullhd60_exposure;
    std::atomic<uint32_t> fullhd60_luma_sample{0};
    unsigned fullhd60_warmup = 0;
    quark_front_scope::Signal cpp_fhd_recording;
    quark_photo_cds::Signal photo_cds;
    bool rear_photo_session = false;
    bool drain_flush_enabled=false,flushing=false;
    unsigned callbacks=0,cancel_callbacks=0,late_cancelled=0,drain_timeouts=0;
    std::thread::id flush_owner;
    std::vector<camera3_stream_t*> flush_streams;
    camera3_stream_t* video_snapshot = nullptr;
    camera3_stream_t* uhd_snapshot_encoder = nullptr;
    bool uhd_jpeg_in_flight = false;
    std::thread uhd_jpeg_worker;
    std::deque<std::pair<Pool*,Job>> uhd_jpeg_jobs;
    std::set<uint32_t> metadata_pending;
    std::set<uint32_t> request_errors;
    std::set<uint32_t> results_started;
    bool close_errors_enabled=false;
    std::vector<std::pair<Pool*,Job>> deferred_close;
    unsigned close_request_errors=0,close_result_errors=0,close_deferred=0;
    unsigned processing=0,reopens=0;
    unsigned hd120_slot_waiters = 0;
    std::chrono::steady_clock::time_point last_submission{};
    int (*reopen_backend)(camera3_device_t**)=nullptr;
    camera_metadata_t* last_settings=nullptr;
    bool template_defaults_enabled=false;
    bool result_policy_enabled=false;
    bool consumer_usage_bridge=false;
    bool configure_handoff=false,cpu_video_pool=false,idle_flush_v64=false,three_streams_v65=false,multi_pipe_ready_v66=false,stream_preflight_v67=false;
    unsigned handoff_waits=0,handoff_waiters=0,handoff_timeouts=0,cpu_video_pools=0;
    unsigned filtered_results=0,dropped_result_fields=0,rejected_results=0;
    camera_metadata_t* template_characteristics=nullptr;
    std::mutex backend_lifecycle;
    std::map<int,camera_metadata_t*> template_cache;
    ~Context() {
        if(last_settings)free_camera_metadata(last_settings);
        if(template_characteristics)free_camera_metadata(template_characteristics);
        for(auto& entry:template_cache)free_camera_metadata(entry.second);
    }
    camera3_device_ops_t* native=nullptr;
    camera3_device_ops_t ops{};
    const camera3_callback_ops_t* client=nullptr;
    Proxy proxy;
    std::mutex lock;
    std::condition_variable wake;
    std::vector<std::unique_ptr<Pool>> pools;
    std::vector<std::unique_ptr<Pool>> retired_pools;
    // Vendor keeps stream pointers after configure returns. Retain every
    // translated descriptor through native close, including failed configure.
    std::vector<std::unique_ptr<camera3_stream_t>> backend_streams_v61;
    bool reconfigure_enabled=false, configuration_failed=false;
    unsigned configurations=0, flushes=0;
    void (*resume)()=nullptr;
    std::map<uint32_t,std::shared_ptr<Frame>> frames;
    unsigned jpeg_capacity=0;
    bool configured=false, closing=false, stopping=false, flushed=false;
    unsigned copied=0, failed=0, imported_count=0;
    bool import_clients=false,async_import=false;
    void (*barrier)()=nullptr;
    Pool* pool(camera3_stream_t* stream) {
        for (auto& item:pools) if(item->stream==stream) return item.get();
        return nullptr;
    }
    Pool* backend_pool_v61(camera3_stream_t* stream) {
        for(auto& item:pools)
            if((item->backend_stream?item->backend_stream:item->stream)==stream)return item.get();
        return nullptr;
    }
};
static std::unique_ptr<Context> active;
inline Context* context(const camera3_device_t* device) {
    return active && active->device==device ? active.get() : nullptr;
}
// Track synchronous re-entry so configure never waits for its own callback.
static thread_local Context* callback_owner_v60=nullptr;
// Keep callback completion in the drain predicate, not just returned handles.
struct CallbackScopeV52 {
    Context* c;Context* previous_owner;
    explicit CallbackScopeV52(Context* owner):c(owner),previous_owner(callback_owner_v60) {
        std::lock_guard<std::mutex> guard(c->lock);++c->callbacks;
        callback_owner_v60=c;
    }
    ~CallbackScopeV52() {
        {std::lock_guard<std::mutex> guard(c->lock);--c->callbacks;}
        callback_owner_v60=previous_owner;c->wake.notify_all();
    }
};
inline bool ready(int fence) {
    if(fence<0) return true;
    pollfd item{fence,POLLIN,0};int rc;
    do {rc=poll(&item,1,3000);} while(rc<0 && errno==EINTR);
    return rc>0 && (item.revents&POLLIN) && !(item.revents&(POLLERR|POLLNVAL));
}
inline bool known_handle(buffer_handle_t h) {
    return h && h->numFds==2 && h->numInts==12 && h->data[2]==0x676d736d &&
        h->data[4]>0 && h->data[4]<=64*1024*1024 && h->data[11]>0 && h->data[12]>0;
}
inline bool import_output_v46(Context* c,Pool* pool,Output& output,uint32_t frame) {
    const auto handle=output.external;
    const bool blob=pool->stream->format==HAL_PIXEL_FORMAT_BLOB;
    const unsigned width=blob?static_cast<unsigned>(handle->data[11]):pool->stream->width;
    const unsigned height=blob?1:pool->stream->height;
    if(blob && (handle->data[12]!=1 || width>static_cast<unsigned>(handle->data[4]) ||
        width<sizeof(camera3_jpeg_blob_t)))return false;
    const auto begin=std::chrono::steady_clock::now();
    android::sp<android::GraphicBuffer> imported=new android::GraphicBuffer(handle,
        android::GraphicBuffer::CLONE_HANDLE,width,height,pool->stream->format,1,
        static_cast<uint64_t>(pool->stream->usage),static_cast<unsigned>(handle->data[11]));
    pool->import_ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();
    ++pool->imports;
    if(imported->initCheck()!=0 || !known_handle(imported->handle)) {
        std::printf("pool_import_v46 failed frame=%u stream=%p rc=%d\n",frame,
            static_cast<void*>(pool->stream),imported->initCheck());return false;
    }
    output.imported=imported;
    {std::lock_guard<std::mutex> guard(c->lock);++c->imported_count;}
    return true;
}
// Called under c->lock by the native result or the existing idle-tail path.
inline void attach_hd60_preview(Context* c, Job& job) {
    const auto pair = job.frame->hd60;
    if (pair.preview < 0 || static_cast<int>(job.output) != pair.encoder) return;
    auto& preview = job.frame->outputs[pair.preview];
    if (preview.queued || preview.completed) return;
    auto* preview_pool = c->pool(preview.pool_stream());
    if (!preview_pool) return;
    preview.queued = true;
    job.preview_pool = preview_pool;
    job.preview_output = pair.preview;
}

struct Hd60PreviewResult {
    camera3_stream_buffer_t buffer{};
    bool notify_error = false;
};

inline void deliver(Context* c,Pool* pool,const Job& job,bool copy,
        buffer_handle_t borrowed_source = nullptr, Hd60PreviewResult* deferred = nullptr,
        const android_ycbcr* borrowed_view = nullptr) {
    CallbackScopeV52 callback_scope(c);
    auto& output=job.frame->outputs[job.output];
    bool already_error=false;
    {std::lock_guard<std::mutex> guard(c->lock);already_error=output.error_notified;}
    // No CPU copy touches an external buffer on cancellation. Do not wait on
    // the private source's release fence merely to return that external buffer.
    const bool fence_ready=copy?ready(job.fence):true;
    const bool source_ready = copy && job.good && fence_ready && !job.frame->request_failed.load();
    bool good = source_ready && !already_error;
    if(job.fence>=0) ::close(job.fence);
    if(good && copy && !output.video_source && c->import_clients && c->async_import)
        good=import_output_v46(c,pool,output,job.frame->number);
    const auto copy_begin=std::chrono::steady_clock::now();
    if (good && output.video_source && !job.source_released) {
        auto pixels = quark_uhd_jpeg::stage(pool->buffers[output.slot]->handle,
                pool->width, pool->height);
        if (pixels) {
            std::lock_guard<std::mutex> guard(c->lock);
            if (!c->closing && !c->stopping && !job.frame->request_failed.load() &&
                    !output.error_notified) {
                Job staged{job.frame, job.output, -1, true, false, true, std::move(pixels)};
                c->uhd_jpeg_jobs.emplace_back(pool, std::move(staged));
                pool->busy[output.slot] = false;
                ALOGI("quark_hal3_uhd_snapshot_staged frame=%u elapsed_ms=%.2f",
                        job.frame->number,std::chrono::duration<double,std::milli>(
                            std::chrono::steady_clock::now()-copy_begin).count());
                c->wake.notify_all();
                return;
            }
        }
        // Report a buffer error through the ordinary delivery path.
        good = false;
    }
    const auto paired_source = job.preview_pool && source_ready ?
            pool->buffers[output.slot]->handle : nullptr;
    auto* mapper = paired_source ? &android::GraphicBufferMapper::get() : nullptr;
    android_ycbcr source_view{};
    const bool shared_lock = mapper && mapper->lockYCbCr(paired_source,
            GRALLOC_USAGE_SW_READ_OFTEN, android::Rect(pool->width, pool->height),
            &source_view) == 0;
    const auto* mapped_input = shared_lock ? &source_view : borrowed_view;
    if (shared_lock) {
        static std::atomic<bool> reported{false};
        if (!reported.exchange(true, std::memory_order_relaxed))
            ALOGI("quark_hd60_share_yuv_read_lock active");
    }
    if(good && copy) {
        const auto source = output.video_source ? android::sp<android::GraphicBuffer>{} :
                pool->buffers[output.slot];
        if(output.stream->format==HAL_PIXEL_FORMAT_BLOB) {
            const auto h=output.external;
            // The installed 32-bit gralloc layout is explicitly gated above.
            const unsigned capacity=static_cast<unsigned>(h->data[11]);
            if(capacity>static_cast<unsigned>(h->data[4]) || capacity<sizeof(camera3_jpeg_blob_t)) good=false;
            else {
                android::sp<android::GraphicBuffer> target=output.imported;
                if(!target.get()) target=new android::GraphicBuffer(h,
                    android::GraphicBuffer::WRAP_HANDLE,capacity,1,HAL_PIXEL_FORMAT_BLOB,1,
                    static_cast<uint64_t>(output.stream->usage),capacity);
                if (output.video_source) {
                    good=job.pixels && target->initCheck()==0 &&
                            quark_uhd_jpeg::copy(*job.pixels,target->handle,capacity,
                                    output.jpeg_quality,output.jpeg_orientation);
                    ALOGI("quark_hal3_uhd_snapshot_result frame=%u good=%d",
                            job.frame->number,good);
                } else {
                    good=quark_copy_blob_v42(source,target,output.jpeg_orientation);
                }
            }
        } else {
            unsigned luma = 0;
            const bool meter = job.frame->meter_fullhd60_luma && !deferred;
            good = quark_copy_yuv_v40(borrowed_source ? borrowed_source : source->handle,
                    output.imported.get() ? output.imported->handle : output.external,
                    pool->stream->width, pool->stream->height, job.frame->number,
                    mapped_input, job.preview_pool || deferred, meter ? &luma : nullptr);
            if (good && meter)
                c->fullhd60_luma_sample.store(quark_fullhd60_ae::pack_sample(job.frame->number, luma),
                        std::memory_order_release);
        }
    } else good=false;
    if(copy && job.good && !output.video_source) {
        pool->copy_ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-copy_begin).count();
        ++pool->copies;
    }
    Hd60PreviewResult preview_result;
    if (job.preview_pool) {
        // The encoder slot stays busy through both copies. The preview's
        // reserved slot was never submitted, so it can be released on error.
        Job preview{job.frame, job.preview_output, -1, paired_source != nullptr};
        deliver(c, job.preview_pool, preview, paired_source != nullptr, paired_source,
                &preview_result, mapped_input);
    }
    // Release the native allocation before returning either framework buffer.
    if (shared_lock && mapper->unlock(paired_source) != 0) {
        good = false;
        if (preview_result.buffer.status == CAMERA3_BUFFER_STATUS_OK) {
            preview_result.buffer.status = CAMERA3_BUFFER_STATUS_ERROR;
            preview_result.notify_error = !job.frame->request_failed.load();
        }
    }
    bool notify_error=false;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        if(output.error_notified || job.frame->request_failed.load())good=false;
        if(!good && !job.frame->request_failed.load() && !output.error_notified) {
            output.error_notified=true;notify_error=true;
        }
    }
    static std::atomic<unsigned> frame_trace_count{0};
    if(frame_trace_count.fetch_add(1)<48)ALOGI(
        "frame_flow_v104 deliver frame=%u stream=%p fmt=%#x size=%ux%u source_ok=%d copy=%d delivered_ok=%d error_notify=%d\n",
        job.frame->number,static_cast<void*>(output.stream),pool->stream->format,pool->stream->width,pool->stream->height,job.good,copy,good,notify_error);
    const auto notify_buffer_error = [&](camera3_stream_t* stream) {
        camera3_notify_msg_t error{};error.type=CAMERA3_MSG_ERROR;
        error.message.error.frame_number=job.frame->number;
        error.message.error.error_stream=stream;
        error.message.error.error_code=CAMERA3_MSG_ERROR_BUFFER;
        c->client->notify(c->client,&error);
    };
    if (notify_error && !job.preview_pool && !deferred) notify_buffer_error(output.stream);
    camera3_stream_buffer_t buffer{};
    buffer.stream=output.stream;buffer.buffer=&output.external;
    buffer.status=good?CAMERA3_BUFFER_STATUS_OK:CAMERA3_BUFFER_STATUS_ERROR;
    buffer.acquire_fence=-1;buffer.release_fence=-1;
    camera3_capture_result_t result{};
    result.frame_number=job.frame->number;result.num_output_buffers=1;result.output_buffers=&buffer;
    bool wake_slot_waiters = false;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        const bool busy_before_v202=pool->busy[output.slot];
        if(!job.return_client_only && !job.source_released)pool->busy[output.slot]=!fence_ready;
        wake_slot_waiters = c->hd120_slot_waiters && busy_before_v202 && !pool->busy[output.slot];
        if(output.video_source)c->uhd_jpeg_in_flight=false;
        output.completed=true;
        if(job.frame->number <= 64)
            ALOGI("pool_bridge_v203 release frame=%u slot=%u busy_before=%d busy_after=%d fence_ready=%d remaining_before=%u",
                job.frame->number,output.slot,busy_before_v202,
                static_cast<int>(pool->busy[output.slot]),fence_ready,
                job.frame->remaining);
        if(!fence_ready)std::printf("pool_fence_v53 retained_slot=%u frame=%u\n",output.slot,job.frame->number);
        if(c->close_errors_enabled && c->metadata_pending.count(job.frame->number))
            c->results_started.insert(job.frame->number);
        if(good) ++c->copied;else ++c->failed;
        if(--job.frame->remaining==0) c->frames.erase(job.frame->number);
    }
    if (wake_slot_waiters) c->wake.notify_all();
    // Keep the Frame alive until the client returns; its handle pointer is stable.
    const double delivery_age_ms=std::chrono::duration<double,std::milli>(
            std::chrono::steady_clock::now()-job.frame->submitted).count();
    static std::atomic<unsigned> delivery_timing_count{0};
    if(delivery_timing_count.fetch_add(1)<64)ALOGI(
        "frame_timing_v143 output_delivery frame=%u age_ms=%.3f good=%d fence_ready=%d",
        job.frame->number,delivery_age_ms,good,fence_ready);
    if (deferred) {
        deferred->buffer = buffer;
        deferred->notify_error = notify_error;
        return;
    }
    if (job.preview_pool) {
        // Both slots are released before callbacks can queue another request.
        if (notify_error) notify_buffer_error(output.stream);
        if (preview_result.notify_error) notify_buffer_error(preview_result.buffer.stream);
        camera3_stream_buffer_t buffers[] = {buffer, preview_result.buffer};
        result.num_output_buffers = 2;
        result.output_buffers = buffers;
        c->client->process_capture_result(c->client, &result);
        return;
    }
    c->client->process_capture_result(c->client,&result);
}
// With no subsequent request, some legacy streams leave one native buffer
// outstanding even though the final metadata was delivered. The client buffer
// is independent of that slot and can be returned with ERROR while the vendor
// retains the internal allocation.
constexpr auto idle_tail_delay=std::chrono::milliseconds(750);
inline bool take_idle_tail(Context* c,Pool* p,Job& job) {
    // HD120 can pause submission during a native wait. Return those buffers
    // on the vendor callback or at native teardown, with ownership intact.
    if (c->high_rate_operation_mode == quark_hd60::kLabOperationMode120)
        return false;
    if(!c->facade || !c->drain_flush_enabled || c->closing || c->flushing ||
            c->processing || p->format==HAL_PIXEL_FORMAT_BLOB ||
            std::chrono::steady_clock::now()-c->last_submission<idle_tail_delay)
        return false;
    for(const auto& entry:c->frames) {
        if(c->metadata_pending.count(entry.first))continue;
        const auto& frame=entry.second;
        for(unsigned i=0;i<frame->outputs.size();++i) {
            auto& out=frame->outputs[i];
            if(out.pool_stream()!=p->stream || out.queued || out.completed ||
                    static_cast<int>(i) == frame->hd60.preview)continue;
            out.queued=true;
            p->quarantined.emplace(out.slot,entry.first);
            job={frame,i,-1,false,true};
            attach_hd60_preview(c, job);
            ALOGI("quark_hal3_return_idle_tail frame=%u slot=%u",entry.first,out.slot);
            return true;
        }
    }
    return false;
}

inline void uhd_jpeg_work(Context* c) {
    for (;;) {
        std::unique_lock<std::mutex> guard(c->lock);
        c->wake.wait(guard,[&]{return c->stopping || !c->uhd_jpeg_jobs.empty();});
        if (c->uhd_jpeg_jobs.empty()) return;
        auto pending = std::move(c->uhd_jpeg_jobs.front());
        c->uhd_jpeg_jobs.pop_front();
        const bool copy = !c->closing && !c->stopping;
        guard.unlock();
        deliver(c,pending.first,pending.second,copy);
    }
}

inline void worker(Context* c,Pool* p) {
    for(;;) {
        Job job;
        {
            std::unique_lock<std::mutex> guard(c->lock);
            while(p->jobs.empty() && !c->stopping && !job.frame) {
                if(take_idle_tail(c,p,job))break;
                const auto deadline=c->last_submission+idle_tail_delay;
                if(!c->frames.empty() && std::chrono::steady_clock::now()<deadline)
                    c->wake.wait_until(guard,deadline);
                else c->wake.wait(guard);
            }
            if(!job.frame) {
                if(p->jobs.empty() && c->stopping)return;
                job=p->jobs.front();p->jobs.pop_front();
            }
            if(job.frame->number <= 64)
                ALOGI("pool_bridge_v203 worker_pop frame=%u slot=%u jobs_after=%zu",
                    job.frame->number,
                    job.frame->outputs[job.output].slot,
                    p->jobs.size());
            if(c->closing && c->close_errors_enabled) {
                c->deferred_close.push_back({p,job});continue;
            }
        }
        if(job.frame->number <= 64)
            ALOGI("pool_bridge_v203 worker_deliver_begin frame=%u slot=%u",
                job.frame->number,job.frame->outputs[job.output].slot);
        deliver(c,p,job,!job.return_client_only);
        if(job.frame->number <= 64)
            ALOGI("pool_bridge_v203 worker_deliver_end frame=%u slot=%u",
                job.frame->number,job.frame->outputs[job.output].slot);
    }
}
inline void result_callback(const camera3_callback_ops_t* callback,const camera3_capture_result_t* result) {
    auto* c=reinterpret_cast<const Proxy*>(callback)->owner;
    static std::atomic<unsigned> callback_entry_v129{0};
    const unsigned callback_sequence=callback_entry_v129.fetch_add(1);
    if(callback_sequence<64)ALOGI("frame_flow_v129 result_entry callback=%p owner=%p result=%p client=%p",
        static_cast<const void*>(callback),static_cast<const void*>(c),
        static_cast<const void*>(result),static_cast<const void*>(c?c->client:nullptr));
    if(!result || !c->client) return;
    CallbackScopeV52 callback_scope(c);
    static std::atomic<unsigned> frame_trace_count{0};
    const unsigned frame_trace=frame_trace_count.fetch_add(1);
    double frame_age_ms=-1.0,native_age_ms=-1.0;
    bool native_returned=false;
    unsigned callbacks_during_native=0;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        auto it=c->frames.find(result->frame_number);
        if(it!=c->frames.end()) {
            const auto now=std::chrono::steady_clock::now();
            auto& frame=*it->second;
            frame_age_ms=std::chrono::duration<double,std::milli>(now-frame.submitted).count();
            ++frame.result_callbacks;
            native_returned=frame.native_returned_valid;
            if(frame.native_started_valid) {
                native_age_ms=std::chrono::duration<double,std::milli>(now-frame.native_started).count();
                if(!native_returned)++frame.callbacks_during_native;
            }
            callbacks_during_native=frame.callbacks_during_native;
        }
    }
    if(frame_trace<64 && frame_age_ms>=0.0)ALOGI(
        "frame_timing_v143 callback frame=%u submit_age_ms=%.3f native_age_ms=%.3f native_returned=%d callbacks_during_native=%u metadata=%d outputs=%u",
        result->frame_number,frame_age_ms,native_age_ms,native_returned,callbacks_during_native,
        result->result!=nullptr,result->num_output_buffers);
    if(result->result && frame_trace<64) {
        int64_t exposure_ns=-1,frame_duration_ns=-1;
        uint8_t ae_state=0xff;
        camera_metadata_ro_entry_t sensor_entry{};
        if(find_camera_metadata_ro_entry(result->result,ANDROID_SENSOR_EXPOSURE_TIME,&sensor_entry)==0 && sensor_entry.count)
            exposure_ns=sensor_entry.data.i64[0];
        if(find_camera_metadata_ro_entry(result->result,ANDROID_SENSOR_FRAME_DURATION,&sensor_entry)==0 && sensor_entry.count)
            frame_duration_ns=sensor_entry.data.i64[0];
        if(find_camera_metadata_ro_entry(result->result,ANDROID_CONTROL_AE_STATE,&sensor_entry)==0 && sensor_entry.count)
            ae_state=sensor_entry.data.u8[0];
        ALOGI("frame_sensor_v144 result frame=%u exposure_ns=%lld frame_duration_ns=%lld ae_state=%u",
            result->frame_number,static_cast<long long>(exposure_ns),
            static_cast<long long>(frame_duration_ns),static_cast<unsigned>(ae_state));
    }
    if(frame_trace<48)ALOGI(
        "frame_flow_v104 result frame=%u metadata=%d partial=%u outputs=%u\n",
        result->frame_number,result->result!=nullptr,result->partial_result,result->num_output_buffers);
    if(result->frame_number <= 64) {
        bool frame_known_v202=false;
        size_t frames_pending_v202=0;
        {
            std::lock_guard<std::mutex> guard(c->lock);
            frame_known_v202=c->frames.count(result->frame_number)!=0;
            frames_pending_v202=c->frames.size();
        }
        ALOGI("pool_bridge_v203 callback frame=%u metadata=%d partial=%u outputs=%u frame_known=%d pending_frames=%zu",
            result->frame_number,result->result!=nullptr,result->partial_result,
            result->num_output_buffers,frame_known_v202,frames_pending_v202);
    }
    // The native API-3.0 result is shorter than the current platform structure.
    // Read only its first four fields, never copy sizeof(camera3_capture_result_t).
    bool metadata_allowed=true;
    if(result->result && c->drain_flush_enabled) {
        std::lock_guard<std::mutex> guard(c->lock);
        metadata_allowed=c->metadata_pending.count(result->frame_number)!=0 && c->request_errors.count(result->frame_number)==0;
        if(metadata_allowed) {
            c->metadata_pending.erase(result->frame_number);c->results_started.erase(result->frame_number);
        }
    }
    if(result->result && metadata_allowed) {
        quark_native_control_audit_v68(result->result,true,result->frame_number);
        unsigned dropped=0;
        camera_metadata_t* owned=c->result_policy_enabled?quark_result_metadata_v56(result->result,&dropped):nullptr;
        if(!c->result_policy_enabled || owned) {
            camera3_capture_result_t metadata{};
            metadata.frame_number=result->frame_number;metadata.result=owned?owned:result->result;metadata.partial_result=1;
            c->client->process_capture_result(c->client,&metadata);
        } else {
            // Complete only the metadata obligation. Buffer ownership and
            // delivery continue below, even when metadata cannot be copied.
            camera3_notify_msg_t error{};error.type=CAMERA3_MSG_ERROR;
            error.message.error.frame_number=result->frame_number;
            error.message.error.error_code=CAMERA3_MSG_ERROR_RESULT;
            c->client->notify(c->client,&error);
        }
        if(c->result_policy_enabled) {
            std::lock_guard<std::mutex> guard(c->lock);
            if(owned){++c->filtered_results;c->dropped_result_fields+=dropped;}
            else ++c->rejected_results;
        }
        if(owned)free_camera_metadata(owned);
    }
    for(unsigned i=0;i<result->num_output_buffers;++i) {
        const auto& buffer=result->output_buffers[i];
        if(frame_trace<48)ALOGI(
            "frame_flow_v104 buffer frame=%u index=%u stream=%p fmt=%#x size=%ux%u status=%u fence=%d handle_present=%d\n",
            result->frame_number,i,static_cast<void*>(buffer.stream),buffer.stream?buffer.stream->format:0,
            buffer.stream?buffer.stream->width:0,buffer.stream?buffer.stream->height:0,
            static_cast<unsigned>(buffer.status),buffer.release_fence,buffer.buffer&&*buffer.buffer);
        std::unique_lock<std::mutex> guard(c->lock);
        auto frame=c->frames.find(result->frame_number);
        Pool* p=c->backend_pool_v61(buffer.stream);
        if(result->frame_number <= 64)
            ALOGI("pool_bridge_v203 buffer_enter frame=%u index=%u stream=%p buffer_ptr=%p handle=%p status=%u fence=%d frame_found=%d pool_found=%d",
                result->frame_number,i,static_cast<void*>(buffer.stream),
                static_cast<const void*>(buffer.buffer),
                static_cast<const void*>(buffer.buffer?*buffer.buffer:nullptr),
                static_cast<unsigned>(buffer.status),buffer.release_fence,
                frame!=c->frames.end(),p!=nullptr);
        if(p && buffer.buffer && !p->quarantined.empty()) {
            auto retired=p->quarantined.begin();
            for(;retired!=p->quarantined.end();++retired) {
                if(retired->second==result->frame_number &&
                        p->handles[retired->first]==*buffer.buffer)break;
            }
            if(retired!=p->quarantined.end()) {
                pollfd fence{buffer.release_fence,POLLIN,0};
                const bool signaled=buffer.release_fence<0 ||
                        (poll(&fence,1,0)>0 && (fence.revents&POLLIN) &&
                         !(fence.revents&(POLLERR|POLLNVAL)));
                if(signaled) {
                    p->busy[retired->first]=false;
                    p->quarantined.erase(retired);
                }
                guard.unlock();
                if(buffer.release_fence>=0)::close(buffer.release_fence);
                c->wake.notify_all();
                continue;
            }
        }
        if(frame==c->frames.end() || !p || !buffer.buffer) {
            if(result->frame_number <= 64)
                ALOGI("pool_bridge_v203 buffer_reject frame=%u reason=missing-frame-pool-or-buffer",
                    result->frame_number);
            guard.unlock();if(buffer.release_fence>=0) ::close(buffer.release_fence);continue;
        }
        auto held=frame->second;
        bool matched=false;
        for(unsigned n=0;n<held->outputs.size();++n) {
            auto& out=held->outputs[n];
            if(out.pool_stream()!=p->stream || p->handles[out.slot]!=*buffer.buffer || out.queued) continue;
            matched=true;
            out.queued=true;
            if(result->frame_number <= 64)
                ALOGI("pool_bridge_v203 buffer_match frame=%u output=%u slot=%u handle=%p jobs_before=%zu",
                    result->frame_number,n,out.slot,
                    static_cast<const void*>(*buffer.buffer),p->jobs.size());
            Job job{held,n,buffer.release_fence,buffer.status==CAMERA3_BUFFER_STATUS_OK};
            attach_hd60_preview(c, job);
            if(c->closing && c->close_errors_enabled) {
                c->deferred_close.push_back({p,job});guard.unlock();
            }
            else if(c->closing) {guard.unlock();deliver(c,p,job,false);}
            else {p->jobs.push_back(job);guard.unlock();c->wake.notify_all();}
            break;
        }
        if(!matched && result->frame_number <= 64) {
            unsigned queued_v202=0;
            unsigned handle_matches_v202=0;
            for(const auto& out:held->outputs) {
                if(out.queued)++queued_v202;
                if(out.pool_stream()==p->stream &&
                        p->handles[out.slot]==*buffer.buffer)
                    ++handle_matches_v202;
            }
            ALOGI("pool_bridge_v203 buffer_unmatched frame=%u outputs=%zu queued=%u handle_matches=%u returned_handle=%p",
                result->frame_number,held->outputs.size(),queued_v202,
                handle_matches_v202,static_cast<const void*>(*buffer.buffer));
        }
        if(!matched && buffer.release_fence>=0) ::close(buffer.release_fence);
    }
}
inline void notify_callback(const camera3_callback_ops_t* callback,const camera3_notify_msg_t* message) {
    auto* c=reinterpret_cast<const Proxy*>(callback)->owner;
    static std::atomic<unsigned> notify_trace_count{0};
    const unsigned notify_trace=notify_trace_count.fetch_add(1);
    if(notify_trace<32)ALOGI("frame_flow_v105 notify owner=%p client=%p type=%u",
        static_cast<void*>(c),static_cast<const void*>(c->client),message?message->type:0xffffffffu);
    if(message && message->type==CAMERA3_MSG_SHUTTER) {
        double age_ms=-1.0;
        bool native_returned=false;
        {
            std::lock_guard<std::mutex> guard(c->lock);
            auto it=c->frames.find(message->message.shutter.frame_number);
            if(it!=c->frames.end()) {
                age_ms=std::chrono::duration<double,std::milli>(
                        std::chrono::steady_clock::now()-it->second->submitted).count();
                native_returned=it->second->native_returned_valid;
            }
        }
        if(notify_trace<64)ALOGI(
            "frame_timing_v143 shutter frame=%u submit_age_ms=%.3f native_returned=%d",
            message->message.shutter.frame_number,age_ms,native_returned);
    }
    CallbackScopeV52 callback_scope(c);
    camera3_notify_msg_t translated{};
    if(message && message->type==CAMERA3_MSG_ERROR &&
            message->message.error.error_code==CAMERA3_MSG_ERROR_BUFFER && message->message.error.error_stream) {
        std::lock_guard<std::mutex> guard(c->lock);
        Pool* p=c->backend_pool_v61(message->message.error.error_stream);
        if(!p)return; // Never expose an unknown vendor stream to the client.

        translated=*message;
        translated.message.error.error_stream=p->stream;
        const auto frame=c->frames.find(message->message.error.frame_number);
        if (frame!=c->frames.end()) {
            for (const auto& out:frame->second->outputs) {
                if (out.pool_stream()==p->stream) {
                    translated.message.error.error_stream=out.stream;
                    break;
                }
            }
        }
        message=&translated;
    } else if(message && message->type==CAMERA3_MSG_ERROR) {
        translated=*message;translated.message.error.error_stream=nullptr;message=&translated;
    }
    bool allowed=true;
    if(c->drain_flush_enabled && message && message->type==CAMERA3_MSG_ERROR) {
        std::lock_guard<std::mutex> guard(c->lock);
        const uint32_t frame=message->message.error.frame_number;
        const int code=message->message.error.error_code;
        if(code==CAMERA3_MSG_ERROR_DEVICE)allowed=true;
        else if(c->request_errors.count(frame))allowed=false;
        else if(code==CAMERA3_MSG_ERROR_REQUEST) {
            c->metadata_pending.erase(frame);c->results_started.erase(frame);c->request_errors.insert(frame);
            auto found=c->frames.find(frame);if(found!=c->frames.end())found->second->request_failed.store(true);
        }
        else if(code==CAMERA3_MSG_ERROR_RESULT) {
            allowed=c->metadata_pending.erase(frame)>0;c->results_started.erase(frame);
        }
        else if(code==CAMERA3_MSG_ERROR_BUFFER) {
            allowed=false;auto found=c->frames.find(frame);
            if(found!=c->frames.end())for(auto& output:found->second->outputs)
                if(output.stream==message->message.error.error_stream && !output.completed && !output.error_notified) {
                    output.error_notified=true;allowed=true;
                    if(c->close_errors_enabled && c->metadata_pending.count(frame))c->results_started.insert(frame);
                    break;
                }
        }
    }
    if(allowed && c->client && c->client->notify)c->client->notify(c->client,message);
}
inline int initialize(const camera3_device_t* d,const camera3_callback_ops_t* callbacks) {
    auto* c=context(d);if(!c || !callbacks || !callbacks->process_capture_result || !callbacks->notify) return -EINVAL;
    c->client=callbacks;
    ALOGI("frame_flow_v105 initialize client=%p result_fn=%d notify_fn=%d proxy=%p backend=%p",
        static_cast<const void*>(callbacks),callbacks->process_capture_result!=nullptr,
        callbacks->notify!=nullptr,static_cast<void*>(&c->proxy.ops),static_cast<void*>(c->backend));
    const int rc=c->native->initialize(c->backend,&c->proxy.ops);
    ALOGI("frame_flow_v105 initialized rc=%d",rc);
    return rc;
}
inline int configure(const camera3_device_t* d,camera3_stream_configuration_t* configuration) {
    auto* c=context(d);
    if(!c || !configuration || !configuration->streams || !configuration->num_streams || configuration->num_streams>(c->three_streams_v65?3u:2u) ||
        c->closing || c->configuration_failed) return -EINVAL;
    if(configuration->num_streams==3 && !c->facade)return -EINVAL;
    // Check before taking the lifecycle lock: a callback must not wait on
    // another configure that is itself waiting for that callback to return.
    if(c->configure_handoff && callback_owner_v60==c)return -EBUSY;
    const auto configure_began=std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lifecycle(c->backend_lifecycle);
    {std::unique_lock<std::mutex> guard(c->lock);
        if(c->flushing && c->flush_owner!=std::this_thread::get_id())return -EBUSY;
        if(!c->frames.empty() || c->processing || c->hd120_slot_waiters)return -EBUSY;
        if(c->drain_flush_enabled && !c->metadata_pending.empty())return -EBUSY;
        if(c->callbacks && c->drain_flush_enabled) {
            if(!c->configure_handoff)return -EBUSY;
            const unsigned before=c->callbacks;++c->handoff_waits;++c->handoff_waiters;
            const bool woke=c->wake.wait_for(guard,std::chrono::milliseconds(250),[&] {
                return !c->callbacks || c->closing || !c->frames.empty() || c->processing || !c->metadata_pending.empty();
            });
            --c->handoff_waiters;if(!woke)++c->handoff_timeouts;
            const bool idle=woke && !c->closing && !c->callbacks && c->frames.empty() &&
                !c->processing && c->metadata_pending.empty() &&
                (!c->flushing || c->flush_owner==std::this_thread::get_id());
            std::printf("configure_handoff_v60 before=%u remaining=%u idle=%d elapsed_ms=%.3f\n",before,c->callbacks,idle,
                std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-configure_began).count());
            if(!idle)return -EBUSY;
        }
    }
    if((c->configured || !c->pools.empty()) && !c->reconfigure_enabled) return -EINVAL;
    {std::lock_guard<std::mutex> guard(c->lock);if(!c->frames.empty() || c->processing)return -EBUSY;}
    std::vector<uint32_t> usage;unsigned processed_streams=0,stall_streams=0;
    for(unsigned i=0;i<configuration->num_streams;++i) {
        auto* s=configuration->streams[i];
        if(!s || s->stream_type!=CAMERA3_STREAM_OUTPUT || !s->width || !s->height || s->width>5248 || s->height>3936 ||
            (s->format!=HAL_PIXEL_FORMAT_BLOB && s->format!=HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED &&
             s->format!=HAL_PIXEL_FORMAT_YCbCr_420_888)) return -EINVAL;
        // Reject ambiguous/unsupported combinations before stopping workers or
        // closing the live backend. Three outputs mean two processed + JPEG.
        for(unsigned previous=0;previous<i;++previous)
            if(configuration->streams[previous]==s)return -EINVAL;
        if(s->format==HAL_PIXEL_FORMAT_BLOB)++stall_streams;else ++processed_streams;
        usage.push_back(s->usage);
    }
    if(c->three_streams_v65 && (processed_streams>2 || stall_streams>1))return -EINVAL;
    const bool fullhd60_requested = configuration->operation_mode == quark_fhd60::kMode;
    const bool hd120_lab = configuration->operation_mode == quark_hd60::kLabOperationMode120;
    const bool hd60_requested = fullhd60_requested || hd120_lab ||
            configuration->operation_mode == quark_hd60::kOperationMode;
    if (hd60_requested) {
        const unsigned width = fullhd60_requested ? 1920 : 1280;
        const unsigned height = fullhd60_requested ? 1080 : 720;
        if (!c->facade || c->front_facing || configuration->num_streams != 2)
            return -EINVAL;
        unsigned encoders = 0;
        for (unsigned i = 0; i < configuration->num_streams; ++i) {
            const auto* stream = configuration->streams[i];
            if (stream->format != HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED ||
                    stream->width != width || stream->height != height)
                return -EINVAL;
            encoders += (usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER) != 0;
        }
        if (encoders != 1) return -EINVAL;
    }
    if(c->stream_preflight_v67)for(unsigned i=0;i<configuration->num_streams;++i) {
        const auto* s=configuration->streams[i];
        if(!quark_advertised_stream_v67(c->template_characteristics,s->format,s->width,s->height)) {
            std::printf("stream_preflight_v67 rejected=%u format=%#x width=%u height=%u before_teardown=1\n",i,s->format,s->width,s->height);
            return -EINVAL;
        }
    }
    {
        std::lock_guard<std::mutex> guard(c->lock);
        c->cpp_fhd_recording.reset();
    }
    const bool replacing=c->configured || !c->pools.empty();
    const quark_front_scope::Signal front_stop(c->front_facing && replacing,
                                             QUARK_FRONT_AXI_SCOPE);
    {
        std::lock_guard<std::mutex> guard(c->lock);
        if(!c->frames.empty() || c->processing)return -EBUSY;
        c->configured=false;c->configuration_failed=true;
        c->rear_photo_session = false;
        c->photo_cds.reset();
    }
    if(replacing) {
        if(c->barrier)c->barrier();
        {std::lock_guard<std::mutex> guard(c->lock);c->stopping=true;c->configured=false;}
        c->wake.notify_all();
        for(auto& pool:c->pools)if(pool->worker.joinable())pool->worker.join();
        if(c->uhd_jpeg_worker.joinable())c->uhd_jpeg_worker.join();
    }
    if(replacing && c->facade) {
        // The public device stays stable. Fully close the legacy device rather
        // than rely on its broken same-instance stream re-registration path.
        const int closed=c->backend?c->backend->common.close(&c->backend->common):0;
        c->hd60_scope.releaseSensorTiming();
        c->backend=nullptr;c->native=nullptr;
        if(closed!=0)return closed;
        {
            std::lock_guard<std::mutex> guard(c->lock);
            c->pools.clear();c->retired_pools.clear();c->backend_streams_v61.clear();
            c->request_errors.clear();c->results_started.clear();
        }
        if(c->resume)c->resume();
        camera3_device_t* replacement=nullptr;
        const int opened=c->reopen_backend?c->reopen_backend(&replacement):-ENOSYS;
        if(opened!=0 || !replacement)return opened?opened:-ENODEV;
        c->backend=replacement;c->native=replacement->ops;
        if(!c->native || !c->native->initialize || !c->native->configure_streams ||
            !c->native->register_stream_buffers || !c->native->process_capture_request ||
            !c->native->construct_default_request_settings || !replacement->common.close)return -ENODEV;
        const int initialized=c->native->initialize(replacement,&c->proxy.ops);
        if(initialized!=0)return initialized;
        for(unsigned n=0;n<configuration->num_streams;++n)configuration->streams[n]->priv=nullptr;
        c->needs_settings=true;++c->reopens;
        std::printf("device_facade_v48 backend_reopened=%u public_device_stable=1\n",c->reopens);
    }
    if(!c->native || !c->backend)return -ENODEV;
    // The CPU consumer remains flexible YUV. The old HAL must see the same
    // implementation-defined VIDEO stream class as its private allocations.
    // An owned descriptor is essential: temporarily editing the public stream
    // is unsafe because the vendor retains its address for requests/callbacks.
    // Diagnostic v157: omit the full-resolution JPEG from the native
    // backend only for the known rear preview + JPEG configuration.
    bool has_preview_yuv_v157=false, has_fullres_blob_v157=false;
    for(unsigned i=0;i<configuration->num_streams;++i) {
        const auto* s=configuration->streams[i];
        has_preview_yuv_v157 |=
                (s->format==HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED ||
                 s->format==HAL_PIXEL_FORMAT_YCbCr_420_888) &&
                s->width==1440 && s->height==1080;
        has_fullres_blob_v157 |= s->format==HAL_PIXEL_FORMAT_BLOB &&
                s->width==5248 && s->height==3936;
    }
    const char* omit_jpeg = std::getenv("QUARK_HAL3_OMIT_JPEG_V157_TEST");
    const bool preview_jpeg_pair = configuration->num_streams == 2 &&
            has_preview_yuv_v157 && has_fullres_blob_v157;
    const bool preview_no_jpeg_v157 = preview_jpeg_pair && omit_jpeg &&
            std::strcmp(omit_jpeg, "1") == 0;
    if (preview_jpeg_pair && !preview_no_jpeg_v157)
        ALOGI("quark_config_v192 jpeg_publico_no_backend");
    std::vector<camera3_stream_t*> native_streams;
    std::vector<camera3_stream_t*> backend_configuration_streams;
    std::vector<bool> omitted_native_stream(configuration->num_streams,false);
    // A PRIVATE ImageReader can report HW_CAMERA_ZSL even in an output-only
    // video session. The Qualcomm backend would classify it as a ZSL channel
    // and leave it without completions while the video channel drains.
    // The rear video preview can reserve a 4K JPEG without requesting it.
    // Give the legacy ISP a private 1080p video output instead. Its buffers
    // belong to the facade; the public JPEG stays outside the native graph.
    camera3_stream_configuration_t private_preview_configuration{};
    camera3_stream_t* private_preview_streams[2]{};
    camera3_stream_t* preview_jpeg = nullptr;
    if (!c->front_facing && c->facade && configuration->num_streams == 2) {
        for (unsigned i = 0; i < 2; ++i) {
            const auto* preview = configuration->streams[i];
            auto* jpeg = configuration->streams[1-i];
            if (preview->format != HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED ||
                    preview->width != 1920 || preview->height != 1080 ||
                    !(usage[i] & GRALLOC_USAGE_HW_TEXTURE) ||
                    (usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER) ||
                    jpeg->format != HAL_PIXEL_FORMAT_BLOB ||
                    jpeg->width != 3840 || jpeg->height != 2160 ||
                    jpeg->data_space != 0x101)
                continue;

            std::unique_ptr<camera3_stream_t> owned(new camera3_stream_t(*jpeg));
            owned->format = HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
            owned->width = 1920;
            owned->height = 1080;
            owned->usage = GRALLOC_USAGE_HW_VIDEO_ENCODER;
            owned->data_space = HAL_DATASPACE_UNKNOWN;
            owned->priv = nullptr;
            private_preview_streams[i] = configuration->streams[i];
            private_preview_streams[1-i] = owned.get();
            private_preview_configuration = *configuration;
            private_preview_configuration.streams = private_preview_streams;
            configuration = &private_preview_configuration;
            usage[1-i] = GRALLOC_USAGE_HW_VIDEO_ENCODER;
            preview_jpeg = jpeg;
            c->backend_streams_v61.push_back(std::move(owned));
            ALOGI("quark_hal3_rear_video_preview_private_1080 dataspace=0x101");
            break;
        }
    }

    // Motorola video mode adds a full-width BLOB for optional video snapshots.
    // Keep that output out of the 1080p native graph to avoid full-resolution VFE.
    camera3_stream_t* video_snapshot = nullptr;
    if (configuration->num_streams == 3) {
        camera3_stream_t* snapshot = nullptr;
        unsigned previews = 0, encoders = 0;
        for (unsigned i = 0; i < configuration->num_streams; ++i) {
            auto* stream = configuration->streams[i];
            const bool front_video_snapshot = c->front_facing &&
                    stream->width == 1920 && stream->height == 1080;
            if (stream->format == HAL_PIXEL_FORMAT_BLOB &&
                    ((stream->width == 5248 && stream->height == 2952) ||
                     front_video_snapshot)) {
                snapshot = stream;
            } else if (stream->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED &&
                    stream->width == 1920 && stream->height == 1080) {
                if (usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER)
                    ++encoders;
                else if ((usage[i] & GRALLOC_USAGE_HW_TEXTURE) ||
                        usage[i] == GRALLOC_USAGE_HW_CAMERA_ZSL)
                    ++previews;
            }
        }
        if (snapshot && previews == 1 && encoders == 1) {
            video_snapshot = snapshot;
            ALOGI("quark_hal3_video_snapshot_held size=%ux%u",
                    snapshot->width, snapshot->height);
        }
    }
    // Open Camera keeps its 4K snapshot output when it starts recording.
    // Route only the two 1080p outputs to the legacy video pipeline.
    if (!video_snapshot && c->facade && !c->front_facing && configuration->num_streams == 3) {
        camera3_stream_t* snapshot = nullptr;
        unsigned previews = 0, encoders = 0;
        for (unsigned i = 0; i < configuration->num_streams; ++i) {
            auto* stream = configuration->streams[i];
            if (stream->format == HAL_PIXEL_FORMAT_BLOB && stream->width == 3840 &&
                    stream->height == 2160 && stream->data_space == 0x101) {
                snapshot = stream;
            } else if (stream->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED &&
                    stream->width == 1920 && stream->height == 1080) {
                if (usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER)
                    ++encoders;
                else if (usage[i] & GRALLOC_USAGE_HW_TEXTURE)
                    ++previews;
            }
        }
        if (snapshot && previews == 1 && encoders == 1) {
            video_snapshot = snapshot;
            ALOGI("quark_hal3_rear_video_recording_snapshot_held");
        }
    }

    camera3_stream_t* uhd_snapshot_encoder = nullptr;
    if (!video_snapshot && c->facade && !c->front_facing && configuration->num_streams == 3) {
        camera3_stream_t* jpeg = nullptr;
        camera3_stream_t* encoder = nullptr;
        bool preview = false;
        for (unsigned i = 0; i < configuration->num_streams; ++i) {
            auto* stream = configuration->streams[i];
            if (stream->stream_type != CAMERA3_STREAM_OUTPUT) continue;
            const bool snapshot_size = quark_uhd_jpeg::supported_size(
                    stream->width, stream->height);
            const bool fullhd = stream->width == quark_uhd_jpeg::kFullHdWidth &&
                    stream->height == quark_uhd_jpeg::kFullHdHeight;
            if (snapshot_size && stream->format == HAL_PIXEL_FORMAT_BLOB &&
                    (stream->data_space == 0x101 ||
                     (fullhd && stream->data_space == HAL_DATASPACE_UNKNOWN))) {
                jpeg = stream;
            } else if (stream->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED) {
                if (snapshot_size && (usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER))
                    encoder = stream;
                if (stream->width == 1920 && stream->height == 1080 &&
                        (usage[i] & GRALLOC_USAGE_HW_TEXTURE) &&
                        !(usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER))
                    preview = true;
            }
        }
        if (jpeg && encoder && preview && jpeg->width == encoder->width &&
                jpeg->height == encoder->height) {
            if (jpeg->width == quark_uhd_jpeg::kFullHdWidth)
                ALOGI("quark_hal3_fullhd_snapshot_reserved");
            video_snapshot = jpeg;
            uhd_snapshot_encoder = encoder;
            ALOGI("quark_hal3_uhd_snapshot_reserved");
        }
    }
    bool video_pair = configuration->num_streams == 2 || video_snapshot;
    bool has_encoder = false;
    for (unsigned i = 0; i < configuration->num_streams; ++i) {
        const auto* stream = configuration->streams[i];
        if (stream == video_snapshot) continue;
        video_pair &= stream->stream_type == CAMERA3_STREAM_OUTPUT &&
                stream->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
        has_encoder |= (usage[i] & GRALLOC_USAGE_HW_VIDEO_ENCODER) != 0;
    }
    std::vector<bool> texture_route(configuration->num_streams, false);
    for(unsigned i=0;i<configuration->num_streams;++i) {
        auto* s=configuration->streams[i];
        if (s == video_snapshot ||
                (preview_no_jpeg_v157 && s->format == HAL_PIXEL_FORMAT_BLOB)) {
            omitted_native_stream[i]=true;
            s->priv=nullptr;
            native_streams.push_back(s); // Keep public/backend indices aligned.
            continue;
        }
        const bool translate=c->cpu_video_pool && c->consumer_usage_bridge &&
            s->format==HAL_PIXEL_FORMAT_YCbCr_420_888 &&
            !(usage[i]&(GRALLOC_USAGE_HW_TEXTURE|GRALLOC_USAGE_HW_VIDEO_ENCODER));
        texture_route[i] = video_pair && has_encoder &&
                usage[i] == GRALLOC_USAGE_HW_CAMERA_ZSL;
        if (translate || texture_route[i]) {
            std::unique_ptr<camera3_stream_t> owned(new camera3_stream_t(*s));
            owned->format = HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
            if (texture_route[i]) {
                owned->usage = GRALLOC_USAGE_HW_TEXTURE;
                ALOGI("quark_hal3_private_video_texture stream=%u size=%ux%u", i,
                        s->width, s->height);
            } else {
                owned->usage &= ~(GRALLOC_USAGE_HW_TEXTURE | GRALLOC_USAGE_SW_WRITE_MASK);
                owned->usage |= GRALLOC_USAGE_HW_VIDEO_ENCODER;
            }
            owned->priv = nullptr;
            native_streams.push_back(owned.get());
            backend_configuration_streams.push_back(owned.get());
            c->backend_streams_v61.push_back(std::move(owned));
        } else {
            native_streams.push_back(s);
            backend_configuration_streams.push_back(s);
        }
    }
    if(backend_configuration_streams.empty())return android::BAD_VALUE;
    camera3_stream_configuration_t native_configuration=*configuration;
    if (hd60_requested)
        native_configuration.operation_mode = CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE;
    native_configuration.num_streams=backend_configuration_streams.size();
    native_configuration.streams=backend_configuration_streams.data();
    if(preview_no_jpeg_v157)ALOGI(
        "preview_no_jpeg_v157 backend_streams=%u public_streams=%u jpeg=omitted",
        native_configuration.num_streams,configuration->num_streams);

    for(unsigned i=0;i<configuration->num_streams;++i) {
        const auto* pub=configuration->streams[i];
        const auto* native=native_streams[i];
        ALOGI("video_flow_v132 configure index=%u total=%u type=%d public_fmt=%#x public_size=%ux%u public_usage=%#llx dataspace=%d rotation=%d native_fmt=%#x native_usage=%#llx native_priv=%p",
            i,configuration->num_streams,pub->stream_type,pub->format,pub->width,pub->height,
            static_cast<unsigned long long>(pub->usage),static_cast<int>(pub->data_space),
            static_cast<int>(pub->rotation),native->format,
            static_cast<unsigned long long>(native->usage),native->priv);
    }
    static std::atomic<unsigned> stream_trace_count_v112{0};
    const unsigned stream_trace_v112=stream_trace_count_v112.fetch_add(1);
    if(stream_trace_v112<8) {
        for(unsigned i=0;i<configuration->num_streams;++i) {
            const auto* pub=configuration->streams[i];const auto* native=native_streams[i];
            ALOGI("stream_flow_v112 configure i=%u public=%p fmt=%#x size=%ux%u usage=%#llx dataspace=%d rotation=%d native=%p native_fmt=%#x native_size=%ux%u native_usage=%#llx native_priv=%p",
                i,static_cast<const void*>(pub),pub->format,pub->width,pub->height,
                static_cast<unsigned long long>(pub->usage),static_cast<int>(pub->data_space),static_cast<int>(pub->rotation),
                static_cast<const void*>(native),native->format,native->width,native->height,
                static_cast<unsigned long long>(native->usage),native->priv);
        }
    }
    // Start the AR0261 timing guard before the front photo or video graph.
    // The daemon only changes the outlier exposure table.
    c->front_sensor_timing.reset();
    quark_front_scope::Signal new_front_sensor_timing(c->front_facing,
                                                    QUARK_FRONT_VIDEO_SCOPE);
    if (c->front_facing)
        ALOGI("quark_hal3_front_sensor_scope active=%d", new_front_sensor_timing.active());
    c->hd60_scope.reset();
    c->fhd60_sensor.reset();
    quark_fhd60::ExposureSession sensor;
    if (fullhd60_requested && !sensor.start()) return -ENODEV;
    // The 120 fps lab session uses the existing five-request vendor queue.
    quark_hd60::Scope new_hd60(hd60_requested, c->native->configure_streams,
            (fullhd60_requested || hd120_lab) ? 2u : 1u, hd120_lab);
    if (hd60_requested && !new_hd60.active()) {
        ALOGE("quark_hd60_scope_v2 init_failed");
        return -ENODEV;
    }
    // The high-speed shape was validated above: rear 1280x720 preview + encoder.
    if (configuration->operation_mode == quark_hd60::kOperationMode) {
        if (new_hd60.acquireSensorTiming())
            ALOGI("quark_hd60_sensor_lease active");
        else
            ALOGW("quark_hd60_sensor_lease unavailable errno=%d", errno);
    }
    int rc=c->native->configure_streams(c->backend,&native_configuration);
    if (hd60_requested) ALOGI("quark_hd60_scope_v2 configure_result=%d", rc);
    if(stream_trace_v112<8)ALOGI("stream_flow_v112 configure_result streams=%u rc=%d",configuration->num_streams,rc);
    if(rc)return rc;
    // Retain old allocations through native reconfigure AND registration of the
    // replacement pools. On any failure, keep them alive until device close.
    {std::lock_guard<std::mutex> guard(c->lock);c->retired_pools=std::move(c->pools);}
    for(unsigned i=0;i<configuration->num_streams;++i) {
        auto* s=configuration->streams[i];
        if(omitted_native_stream[i]) {
            s->max_buffers=1;
            if (s == video_snapshot) {
                if (uhd_snapshot_encoder) s->usage |= GRALLOC_USAGE_SW_WRITE_OFTEN;
                s->usage |= usage[i] | GRALLOC_USAGE_HW_CAMERA_WRITE;
                continue;
            }
            ALOGI("preview_no_jpeg_v157 skipped JPEG pool stream=%u size=%ux%u",
                    i,s->width,s->height);
            continue;
        }
        auto* backend_stream=native_streams[i];
        if(backend_stream!=s) {
            s->priv=backend_stream->priv;
            std::printf("stream_bridge_v61 stream=%u public_format=%#x native_format=%#x distinct=1 native_usage=%#x\n",
                i,s->format,backend_stream->format,backend_stream->usage);
        }
        s->usage|=usage[i]|GRALLOC_USAGE_HW_CAMERA_WRITE;
        const bool blob=s->format==HAL_PIXEL_FORMAT_BLOB;
        // This adapter writes external YUV through the CPU, not through ISP DMA.
        // Advertise that producer requirement; keep JPEG outside this experiment.
        if(c->consumer_usage_bridge && !blob)s->usage|=GRALLOC_USAGE_SW_WRITE_OFTEN;
        if(blob && !c->jpeg_capacity) return -EINVAL;
        const bool encoder = (s->usage & GRALLOC_USAGE_HW_VIDEO_ENCODER) != 0;
        const unsigned count = blob ? 1 : (hd120_lab ? 14 : (fullhd60_requested ? 9 : 7));
        bool retained=false;
        {
            std::lock_guard<std::mutex> guard(c->lock);
            for(auto& previous:c->retired_pools) {
                if(!previous || previous->stream!=s || previous->channel!=s->priv)continue;
                // Existing HAL-3.0 streams must not be registered a second time.
                // A changed geometry on the same retained channel needs a new
                // stream object/channel, not reinterpretation of the old pool.
                if(previous->width!=s->width || previous->height!=s->height || previous->format!=s->format)return -EINVAL;
                if (previous->buffers.size() != count) continue;
                s->max_buffers=previous->buffers.size();
                c->pools.push_back(std::move(previous));retained=true;break;
            }
        }
        if(retained) {
            std::printf("pool_reuse_v47 stream=%u retained=1 registration_skipped=1\n",i);
            continue;
        }
        std::unique_ptr<Pool> p(new Pool);p->stream=s;p->backend_stream=backend_stream;
        p->width=s->width;p->height=s->height;p->format=s->format;p->channel=s->priv;
        if (fullhd60_requested && !blob) {
            ALOGI("quark_hal3_fullhd60_buffers count=%u encoder=%d",
                    count, encoder);
        }
        uint64_t allocation_usage=s->usage;
        if (texture_route[i]) {
            // Only the internally allocated buffers are registered with the
            // native HAL. Keep the public consumer's original usage flags.
            allocation_usage &= ~static_cast<uint64_t>(GRALLOC_USAGE_HW_CAMERA_ZSL);
            allocation_usage |= GRALLOC_USAGE_HW_CAMERA_WRITE | GRALLOC_USAGE_HW_TEXTURE;
        }
        int allocation_format=s->format;
        const char* cached=std::getenv("QUARK_HAL3_CACHED_INTERNAL_POOL_TEST");
        if(!blob && cached && std::strcmp(cached,"1")==0) {
            allocation_usage&=~(static_cast<uint64_t>(GRALLOC_USAGE_SW_READ_MASK)|static_cast<uint64_t>(GRALLOC_USAGE_SW_WRITE_MASK));
            allocation_usage|=GRALLOC_USAGE_SW_READ_OFTEN;
        }
        const bool cpu_video=c->cpu_video_pool && c->consumer_usage_bridge &&
            s->format==HAL_PIXEL_FORMAT_YCbCr_420_888 &&
            !(usage[i]&(GRALLOC_USAGE_HW_TEXTURE|GRALLOC_USAGE_HW_VIDEO_ENCODER));
        if(cpu_video) {
            // Distinct private VIDEO transport avoids two legacy PREVIEW
            // channels. Keep the public flexible-YUV stream unchanged.
            allocation_usage&=~static_cast<uint64_t>(GRALLOC_USAGE_HW_TEXTURE);
            allocation_usage|=GRALLOC_USAGE_HW_VIDEO_ENCODER;
            allocation_format=HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
            std::printf("pool_cpu_video_v60 stream=%u public_format=%#x private_format=%#x public_usage=%#x private_usage=%#llx\n",
                i,s->format,allocation_format,s->usage,static_cast<unsigned long long>(allocation_usage));
        }
        bool fallback_texture=false;
        if(c->consumer_usage_bridge && !blob &&
                !(allocation_usage&(GRALLOC_USAGE_HW_TEXTURE|GRALLOC_USAGE_HW_VIDEO_ENCODER))) {
            // Only the private pool is registered with the old Qualcomm HAL.
            // It recognizes texture/video buffers; CPU-only consumers still
            // receive their own YUV buffer, populated by the existing copier.
            allocation_usage|=GRALLOC_USAGE_HW_TEXTURE;fallback_texture=true;
        }
        if(c->consumer_usage_bridge)std::printf("pool_backend_v59 stream=%u fallback_texture=%d public_usage=%#x private_usage=%#llx\n",
            i,fallback_texture,s->usage,static_cast<unsigned long long>(allocation_usage));
        std::printf("pool_allocation_v47 stream=%u consumer_usage=%#x allocation_usage=%#llx\n",
            i,s->usage,static_cast<unsigned long long>(allocation_usage));
        for(unsigned n=0;n<count;++n) {
            android::sp<android::GraphicBuffer> b=new android::GraphicBuffer(blob?c->jpeg_capacity:s->width,
                blob?1:s->height,allocation_format,1,allocation_usage,"quark-hal3-internal-pool-v47");
            if(b->initCheck()!=0 || !known_handle(b->handle)) return -ENOMEM;
            if(c->consumer_usage_bridge && n==0)std::printf("pool_buffer_v59 stream=%u requested_format=%#x native_format=%#x private_flags=%#x\n",
                i,s->format,b->handle->data[10],b->handle->data[3]);
            // Verified registerBuffers in this Quark vendor checks private
            // flags bit 16 (video) or bit 20 (texture). It logs unsupported
            // allocations but can still return success, failing later at ISP
            // start. Reject before registration rather than poison the ISP.
            if(c->consumer_usage_bridge && !blob &&
                    !(static_cast<uint32_t>(b->handle->data[3])&((1u<<16)|(1u<<20)))) {
                std::printf("pool_buffer_v59 unsupported_legacy_class stream=%u flags=%#x\n",i,b->handle->data[3]);
                return -EINVAL;
            }
            p->buffers.push_back(b);p->handles.push_back(b->handle);p->busy.push_back(false);
        }
        for(auto& h:p->handles) p->pointers.push_back(&h);
        camera3_stream_buffer_set_t set{};set.stream=backend_stream;set.num_buffers=count;set.buffers=p->pointers.data();
        static std::atomic<unsigned> register_trace_count_v126{0};
        const unsigned register_trace_v126=register_trace_count_v126.fetch_add(1);
        const native_handle_t* first_handle=p->handles.empty()?nullptr:p->handles[0];
        const int first_flags=first_handle && first_handle->numInts>3?first_handle->data[3]:-1;
        if(register_trace_v126<16)ALOGI(
            "pool_register_v126 begin stream=%u format=%#x size=%ux%u channel=%p count=%u allocation_format=%#x allocation_usage=%#llx callback=%d handle=%p fds=%d ints=%d flags=%#x",
            i,backend_stream->format,backend_stream->width,backend_stream->height,backend_stream->priv,count,
            allocation_format,static_cast<unsigned long long>(allocation_usage),
            c->native->register_stream_buffers!=nullptr,static_cast<const void*>(first_handle),
            first_handle?first_handle->numFds:-1,first_handle?first_handle->numInts:-1,first_flags);
        // Retain allocations even if registration partially succeeds then fails.
        {std::lock_guard<std::mutex> guard(c->lock);c->pools.push_back(std::move(p));}
        rc=c->native->register_stream_buffers(c->backend,&set);
        if(register_trace_v126<16)ALOGI("pool_register_v126 result stream=%u rc=%d",i,rc);
        std::printf("stream_register_v61 stream=%u native_format=%#x rc=%d\n",i,backend_stream->format,rc);
        if(rc)return rc;
        if(cpu_video)++c->cpu_video_pools;
        s->max_buffers=count;
        std::printf("pool_adapter_v44 configured_stream=%u buffers=%u format=%d usage=%#x\n",i,count,s->format,s->usage);
    }
    {std::lock_guard<std::mutex> guard(c->lock);c->retired_pools.clear();}
    {std::lock_guard<std::mutex> guard(c->lock);c->stopping=false;c->flushed=false;c->configuration_failed=false;}
    ++c->configurations;
    for(auto& p:c->pools) p->worker=std::thread(worker,c,p.get());
    if(uhd_snapshot_encoder)c->uhd_jpeg_worker=std::thread(uhd_jpeg_work,c);
    if(c->resume)c->resume();
    c->front_sensor_timing.swap(new_front_sensor_timing);
    c->hd60_scope.swap(new_hd60);
    c->fhd60_sensor.swap(sensor);
    c->fullhd60_exposure = {};
    c->fullhd60_warmup = 0;
    c->fullhd60_luma_sample.store(0, std::memory_order_relaxed);
    c->high_rate_operation_mode = c->hd60_scope.active() ? configuration->operation_mode : 0;
    if (fullhd60_requested && c->hd60_scope.active())
        ALOGI("quark_hal3_fullhd60_preview_session active");
    if (hd120_lab && c->hd60_scope.active())
        ALOGI("quark_hal3_hd120_lab active idle_tail=0");
    if (c->hd60_scope.active()) ALOGI("quark_hal3_hd60_rom active");
    {
        std::lock_guard<std::mutex> guard(c->lock);
        if (preview_jpeg) {
            preview_jpeg->max_buffers = 1;
            preview_jpeg->usage |= GRALLOC_USAGE_HW_CAMERA_WRITE;
            preview_jpeg->priv = nullptr;
        }
        c->video_snapshot = preview_jpeg ? preview_jpeg : video_snapshot;
        c->uhd_snapshot_encoder = uhd_snapshot_encoder;
        // Video graphs can also include a BLOB for video snapshots.
        c->rear_photo_session = c->facade && !c->front_facing &&
                processed_streams > 0 && stall_streams == 1 &&
                std::none_of(usage.begin(), usage.end(), [](uint32_t flags) {
                    return (flags & GRALLOC_USAGE_HW_VIDEO_ENCODER) != 0;
                });
        if (c->rear_photo_session) c->photo_cds.acquire();
        ALOGI("quark_photo_cds mode=%d active=%d",
                c->rear_photo_session, c->photo_cds.active());
        c->configured = true;
    }
    if(c->configure_handoff)std::printf("configure_timing_v60 elapsed_ms=%.3f\n",
        std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-configure_began).count());
    std::printf("pool_lifecycle_v46 configured=%u replaced=%d observer_resumed=%d\n",
        c->configurations,replacing,c->resume!=nullptr);
    return 0;
}
inline int register_buffers(const camera3_device_t* d,const camera3_stream_buffer_set_t*) {
    auto* c=context(d);return c && c->configured ? 0:-EINVAL;
}
inline const camera_metadata_t* settings(const camera3_device_t* d,int type) {
    auto* c=context(d);if(!c)return nullptr;
    std::lock_guard<std::mutex> lifecycle(c->backend_lifecycle);
    if(!c->native || !c->backend)return nullptr;
    if(!c->facade)return c->native->construct_default_request_settings(c->backend,type);
    auto found=c->template_cache.find(type);
    if(found!=c->template_cache.end())return found->second;
    const camera_metadata_t* original=c->native->construct_default_request_settings(c->backend,type);
    quark_native_control_audit_v68(original,false,static_cast<unsigned>(type));
    camera_metadata_t* copied=c->template_defaults_enabled?
        quark_template_defaults_v54(original,c->template_characteristics,type):
        (original?clone_camera_metadata(original):nullptr);
    if(copied)c->template_cache[type]=copied;
    return copied;
}
// A request arriving during flush is accepted and failed synchronously.
// Preserve acquire fences as independent release-fence duplicates; never wait
// on or mark those fences failed. No native request or buffer pool is touched.
inline int cancel_request(Context* c, camera3_capture_request_t* r,
        std::unique_lock<std::mutex>& guard, bool cancelled_for_snapshot = false) {
    if(!c->client || (!r->settings && !c->last_settings))return -EINVAL;
    std::vector<buffer_handle_t> handles;
    std::vector<camera3_stream_buffer_t> returned;
    for(unsigned n=0;n<r->num_output_buffers;++n) {
        const auto& b=r->output_buffers[n];
        bool found = b.stream && b.stream == c->video_snapshot;
        if (cancelled_for_snapshot) {
            found |= c->pool(b.stream) != nullptr;
        } else {
            for (auto* stream : c->flush_streams) found |= stream == b.stream;
        }
        if(!found || !b.buffer || !known_handle(*b.buffer) || b.status!=CAMERA3_BUFFER_STATUS_OK)return -EINVAL;
        for(unsigned p=0;p<n;++p)if(r->output_buffers[p].stream==b.stream)return -EINVAL;
        handles.push_back(*b.buffer);
    }
    camera_metadata_t* remembered=r->settings?clone_camera_metadata(r->settings):nullptr;
    if(r->settings && !remembered)return -ENOMEM;
    for(unsigned n=0;n<r->num_output_buffers;++n) {
        camera3_stream_buffer_t b=r->output_buffers[n];b.buffer=&handles[n];
        b.status=CAMERA3_BUFFER_STATUS_ERROR;b.release_fence=-1;
        if(b.acquire_fence>=0) {
            b.release_fence=::dup(b.acquire_fence);
            if(b.release_fence<0) {
                const int error=-errno;
                for(auto& old:returned)if(old.release_fence>=0)::close(old.release_fence);
                if(remembered)free_camera_metadata(remembered);
                return error;
            }
        }
        b.acquire_fence=-1;returned.push_back(b);
    }
    if(remembered) {if(c->last_settings)free_camera_metadata(c->last_settings);c->last_settings=remembered;}
    c->request_errors.insert(r->frame_number);
    ++c->cancel_callbacks;
    if (!cancelled_for_snapshot) ++c->late_cancelled;
    guard.unlock();
    for(unsigned n=0;n<r->num_output_buffers;++n) {
        const int fence=r->output_buffers[n].acquire_fence;bool duplicate=false;
        for(unsigned p=0;p<n;++p)duplicate|=r->output_buffers[p].acquire_fence==fence;
        if(fence>=0 && !duplicate)::close(fence);
    }
    camera3_notify_msg_t error{};error.type=CAMERA3_MSG_ERROR;
    error.message.error.frame_number=r->frame_number;error.message.error.error_code=CAMERA3_MSG_ERROR_REQUEST;
    c->client->notify(c->client,&error);
    camera3_capture_result_t result{};result.frame_number=r->frame_number;
    result.num_output_buffers=returned.size();result.output_buffers=returned.data();
    c->client->process_capture_result(c->client,&result);
    guard.lock();--c->cancel_callbacks;guard.unlock();c->wake.notify_all();
    return 0;
}
inline Hd60PreviewPair hd60_preview_pair(const camera3_capture_request_t& request,
        const camera_metadata_t* metadata, bool rear_facade, unsigned operation_mode) {
    Hd60PreviewPair pair;
    if (!operation_mode || !rear_facade || request.num_output_buffers != 2 || !metadata)
        return pair;
    const bool hd120_lab = operation_mode == quark_hd60::kLabOperationMode120;
    const int32_t expected_fps = hd120_lab ? 120 : 60;
    camera_metadata_ro_entry_t fps{};
    if (find_camera_metadata_ro_entry(metadata, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &fps) ||
            fps.type != TYPE_INT32 || fps.count != 2 || fps.data.i32[0] != expected_fps ||
            fps.data.i32[1] != expected_fps)
        return pair;
    const bool fullhd = operation_mode == quark_fhd60::kMode;
    const unsigned width = fullhd ? 1920 : 1280;
    const unsigned height = fullhd ? 1080 : 720;
    for (unsigned i = 0; i < request.num_output_buffers; ++i) {
        const auto* stream = request.output_buffers[i].stream;
        if (!stream || stream->stream_type != CAMERA3_STREAM_OUTPUT ||
                stream->format != HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED ||
                stream->width != width || stream->height != height)
            return {};
        if (stream->usage & GRALLOC_USAGE_HW_VIDEO_ENCODER)
            pair.encoder = static_cast<int>(i);
        else if (stream->usage & GRALLOC_USAGE_HW_TEXTURE)
            pair.preview = static_cast<int>(i);
    }
    if (pair.encoder < 0 || pair.preview < 0) return {};
    return pair;
}

inline int request(const camera3_device_t* d,camera3_capture_request_t* r) {
    using PublishFhdSubmission = void (*)(uint32_t, uint32_t, uint32_t);
    static const auto publish_fhd = []() -> PublishFhdSubmission {
        char value[PROP_VALUE_MAX] = {};
        if (__system_property_get("debug.quark.hal3.fhdsubmit", value) != 1 ||
                value[0] != '1') return nullptr;
        return reinterpret_cast<PublishFhdSubmission>(
                dlsym(RTLD_DEFAULT, "quark_hal3_publish_fhd_submission"));
    }();
    // v221: Android frame numbers restart at zero for every new camera
    // session. Discard the previous session's correlation value before the
    // first v218 write, and create the state file if it is missing.
    if (r && r->frame_number == 0) {
        const char* submitted_path_v221 =
                "/data/misc/media/quark-submitted-frame.bin";
        const int submitted_fd_v221 = open(
                submitted_path_v221,
                O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                0660);
        if (submitted_fd_v221 >= 0) {
            close(submitted_fd_v221);
            ALOGI("submitted_frame_reset_v221 frame=0 rc=0 path=%s",
                    submitted_path_v221);
        } else {
            ALOGE("submitted_frame_reset_v221 frame=0 rc=%d path=%s",
                    -errno, submitted_path_v221);
        }
    }

    auto* c=context(d);
    if(!c || !r || r->input_buffer || !r->output_buffers || !r->num_output_buffers || r->num_output_buffers>(c->three_streams_v65?3u:2u)) return -EINVAL;
    std::shared_ptr<Frame> frame(new Frame);frame->number=r->frame_number;frame->remaining=r->num_output_buffers;
    frame->submitted=std::chrono::steady_clock::now();
    std::vector<camera3_stream_buffer_t> buffers;
    std::vector<int> acquire_fences;
    std::unique_lock<std::mutex> guard(c->lock);
    if(c->drain_flush_enabled && c->flushing)return cancel_request(c,r,guard);
    if(!c->configured || c->closing || c->flushed || c->frames.count(r->frame_number)) return -EINVAL;
    if(c->facade && c->needs_settings && !r->settings && !c->last_settings)return -EINVAL;
    const unsigned high_rate_mode = c->hd60_scope.active() ? c->high_rate_operation_mode : 0;
    if (high_rate_mode == quark_hd60::kLabOperationMode120) {
        const auto can_submit = [&] {
            if (c->closing || c->flushing || c->flushed || !c->configured) return true;
            for (unsigned i = 0; i < r->num_output_buffers; ++i) {
                const auto* pool = c->pool(r->output_buffers[i].stream);
                if (pool && std::find(pool->busy.begin(), pool->busy.end(), false) == pool->busy.end())
                    return false;
            }
            return true;
        };
        if (!can_submit()) {
            // Release the mutex before waiting. The vendor and copy callbacks
            // keep ownership of their buffers until the ordinary release path.
            ++c->hd120_slot_waiters;
            const bool ready = c->wake.wait_for(guard, std::chrono::milliseconds(25), can_submit);
            --c->hd120_slot_waiters;
            c->wake.notify_all();
            if (c->closing || c->flushed || !c->configured) return -EINVAL;
            if (c->flushing) return cancel_request(c, r, guard);
            if (!ready)
                ALOGI("quark_hd120_slot_wait_timeout frame=%u", r->frame_number);
            else
                frame->submitted = std::chrono::steady_clock::now();
        }
    }
    frame->hd60 = hd60_preview_pair(*r, r->settings ? r->settings : c->last_settings,
            c->facade && !c->front_facing, high_rate_mode);
    const bool uhd_snapshot = c->uhd_snapshot_encoder &&
            r->num_output_buffers == 1 && r->output_buffers[0].stream == c->video_snapshot;
    if (uhd_snapshot && (c->needs_settings || !c->last_settings || c->uhd_jpeg_in_flight))
        return cancel_request(c, r, guard, true);
    if (c->video_snapshot && !uhd_snapshot) {
        for (unsigned i = 0; i < r->num_output_buffers; ++i) {
            if (r->output_buffers[i].stream == c->video_snapshot) {
                ALOGI("quark_hal3_video_snapshot_rejected frame=%u", r->frame_number);
                return cancel_request(c, r, guard, true);
            }
        }
    }
    auto rollback=[&]{for(auto& out:frame->outputs) c->pool(out.pool_stream())->busy[out.slot]=false;};
    for(unsigned i=0;i<r->num_output_buffers;++i) {
        const auto& b=r->output_buffers[i];
        Pool* p=c->pool(uhd_snapshot ? c->uhd_snapshot_encoder : b.stream);
        if(!p || !b.buffer || !known_handle(*b.buffer) || b.status!=CAMERA3_BUFFER_STATUS_OK) {rollback();return -EINVAL;}
        if(b.stream->format!=HAL_PIXEL_FORMAT_BLOB &&
            (static_cast<unsigned>((*b.buffer)->data[11])<b.stream->width ||
             static_cast<unsigned>((*b.buffer)->data[12])<b.stream->height)) {rollback();return -EINVAL;}
        for(auto& previous:frame->outputs) if(previous.stream==b.stream) {rollback();return -EINVAL;}
        uint32_t busy_mask_v202=0;
        for(unsigned busy_slot_v202=0;
                busy_slot_v202<p->busy.size() && busy_slot_v202<32;
                ++busy_slot_v202)
            if(p->busy[busy_slot_v202])
                busy_mask_v202|=(1u<<busy_slot_v202);
        unsigned slot=0;while(slot<p->busy.size() && p->busy[slot]) ++slot;
        if(r->frame_number <= 64)
            ALOGI("pool_bridge_v203 request frame=%u output=%u busy_mask=%#x slots=%zu selected=%u jobs=%zu pending_frames=%zu",
                r->frame_number,i,busy_mask_v202,p->busy.size(),slot,
                p->jobs.size(),c->frames.size());
        if(slot==p->busy.size()) {
            if(r->frame_number <= 64)
                ALOGI("pool_bridge_v203 request_reject frame=%u output=%u reason=no-free-slot busy_mask=%#x",
                    r->frame_number,i,busy_mask_v202);
            if (high_rate_mode == quark_hd60::kLabOperationMode120) {
                unsigned native_pending = 0;
                for (const auto& entry : c->frames) {
                    const auto& pending = *entry.second;
                    for (unsigned output = 0; output < pending.outputs.size(); ++output) {
                        const auto& item = pending.outputs[output];
                        if (item.pool_stream() == p->stream && !item.queued && !item.completed &&
                                static_cast<int>(output) != pending.hd60.preview)
                            ++native_pending;
                    }
                }
                ALOGI("quark_hd120_pool_full frame=%u output=%u native_pending=%u jobs=%zu quarantined=%zu",
                        r->frame_number, i, native_pending, p->jobs.size(), p->quarantined.size());
            }
            rollback();return -EAGAIN;
        }
        if(!ready(b.acquire_fence)) {rollback();return -ETIMEDOUT;}
        android::sp<android::GraphicBuffer> imported;
        if(uhd_snapshot || (c->import_clients && !c->async_import)) {
            const auto handle=*b.buffer;
            const bool blob=b.stream->format==HAL_PIXEL_FORMAT_BLOB;
            const unsigned width=blob?static_cast<unsigned>(handle->data[11]):b.stream->width;
            const unsigned height=blob?1:b.stream->height;
            if(blob && (handle->data[12]!=1 || width>static_cast<unsigned>(handle->data[4]) ||
                width<sizeof(camera3_jpeg_blob_t))) {rollback();return -EINVAL;}
            // CLONE_HANDLE duplicates/imports the handle. Never register or unmap
            // the caller's original handle; its address space belongs to the client.
            imported=new android::GraphicBuffer(handle,android::GraphicBuffer::CLONE_HANDLE,
                width,height,b.stream->format,1,static_cast<uint64_t>(b.stream->usage),
                static_cast<unsigned>(handle->data[11]));
            if(imported->initCheck()!=0 || !known_handle(imported->handle)) {
                std::printf("pool_import_v45 failed frame=%u stream=%p rc=%d\n",
                    r->frame_number,static_cast<void*>(b.stream),imported->initCheck());
                rollback();return -EINVAL;
            }
            ++c->imported_count;
        }
        Output out{b.stream,*b.buffer,slot,false,imported};
        if (uhd_snapshot) {
            out.video_source = p->stream;
            camera_metadata_ro_entry_t field{};
            if (r->settings && find_camera_metadata_ro_entry(r->settings,
                        ANDROID_JPEG_QUALITY,&field)==0 && field.count)
                out.jpeg_quality=std::max(1,std::min(100,static_cast<int>(field.data.u8[0])));
        }
        // Apply the requested EXIF orientation on the JPEG paths that clear
        // rotation in the legacy encoder, and on video snapshots.
        if (b.stream->format == HAL_PIXEL_FORMAT_BLOB &&
                (uhd_snapshot ||
                 (c->front_facing && b.stream->width == 1920 && b.stream->height == 1080) ||
                 (!c->front_facing && b.stream->width == 5248 && b.stream->height == 3936))) {
            const auto* settings = r->settings ? r->settings : c->last_settings;
            camera_metadata_ro_entry_t orientation{};
            if (settings && find_camera_metadata_ro_entry(settings,
                        ANDROID_JPEG_ORIENTATION, &orientation) == 0 &&
                        orientation.type == TYPE_INT32 && orientation.count == 1)
                out.jpeg_orientation = orientation.data.i32[0];
        }
        p->busy[slot]=true;
        frame->outputs.push_back(std::move(out));
        camera3_stream_buffer_t internal=b;internal.stream=p->backend_stream?p->backend_stream:p->stream;internal.buffer=&p->handles[slot];internal.acquire_fence=-1;internal.release_fence=-1;
        if (static_cast<int>(i) != frame->hd60.preview) buffers.push_back(internal);
        if (b.acquire_fence >= 0) acquire_fences.push_back(b.acquire_fence);
    }
    if (frame->hd60.preview >= 0) {
        static std::atomic<bool> reported{false};
        if (!reported.exchange(true, std::memory_order_relaxed))
            ALOGI("quark_hal3_hd60_preview_from_video active");
    }
    if(c->multi_pipe_ready_v66) {
        std::stable_sort(buffers.begin(),buffers.end(),[](const camera3_stream_buffer_t& a,const camera3_stream_buffer_t& b) {
            return (a.stream->format==HAL_PIXEL_FORMAT_BLOB)<(b.stream->format==HAL_PIXEL_FORMAT_BLOB);
        });
        std::printf("multi_request_v66 frame=%u outputs=%zu jpeg_last=%d\n",r->frame_number,buffers.size(),
            !buffers.empty() && buffers.back().stream->format==HAL_PIXEL_FORMAT_BLOB);
    }
    camera_metadata_t* remembered=c->facade && r->settings && !uhd_snapshot?
            clone_camera_metadata(r->settings):nullptr;
    if(c->facade && r->settings && !uhd_snapshot && !remembered) {rollback();return -ENOMEM;}
    std::unique_ptr<camera_metadata_t, decltype(&free_camera_metadata)> snapshot_settings(
            uhd_snapshot ? clone_camera_metadata(c->last_settings) : nullptr,
            free_camera_metadata);
    if (uhd_snapshot && !snapshot_settings) {
        rollback();
        return -ENOMEM;
    }
    if (uhd_snapshot) c->uhd_jpeg_in_flight=true;
    c->frames[r->frame_number]=frame;
    // On a fresh boot the daemon may create the request map during stream start.
    if (c->rear_photo_session && !c->photo_cds.active()) c->photo_cds.acquire();
    // Scope the CPP vote to Full HD encoder requests on either camera.
    bool fhd_recording = false;
    bool other_capture = false;
    if (c->facade && !r->input_buffer) {
        for (unsigned i = 0; i < r->num_output_buffers; ++i) {
            const auto* stream = r->output_buffers[i].stream;
            const bool encoder = stream->usage & GRALLOC_USAGE_HW_VIDEO_ENCODER;
            const bool full_hd = stream->width == 1920 && stream->height == 1080;
            fhd_recording |= encoder && full_hd;
            other_capture |= stream->format == HAL_PIXEL_FORMAT_BLOB || (encoder && !full_hd);
        }
    }
    if (fhd_recording && !other_capture) {
        if (!c->cpp_fhd_recording.active()) {
            const char* path = std::getenv("QUARK_HAL3_REQUEST_MAP_PATH");
            quark_front_scope::Signal scope(path && *path, path);
            if (scope.active()) {
                ALOGI("quark_cpp_fhd_recording active front=%d", c->front_facing);
            }
            c->cpp_fhd_recording.swap(scope);
        }
    } else {
        c->cpp_fhd_recording.reset();
    }
    c->last_submission=std::chrono::steady_clock::now();
    if(c->drain_flush_enabled)c->metadata_pending.insert(r->frame_number);
    if (c->needs_settings) c->backend_first_frame = r->frame_number;
    const uint32_t backend_first_frame = c->backend_first_frame;
    ++c->processing;guard.unlock();
    {
        QuarkHal3SubmittedRequest submission{
                r->frame_number, 0, backend_first_frame};
        for (const auto& buffer : buffers) {
            const auto* stream = buffer.stream;
            if (stream->format == HAL_PIXEL_FORMAT_BLOB &&
                    stream->width == 5248 && stream->height == 3936)
                submission.flags |= QUARK_HAL3_SUBMITTED_STILL;
            if (!c->front_facing && (stream->usage & GRALLOC_USAGE_HW_VIDEO_ENCODER)) {
                if (stream->width == 1920 && stream->height == 1080)
                    submission.flags |= QUARK_HAL3_SUBMITTED_REAR_FHD_VIDEO;
                else if (stream->width == 1280 && stream->height == 720) {
                    submission.flags |= QUARK_HAL3_SUBMITTED_REAR_HD_VIDEO;
                    if (c->hd60_scope.active())
                        submission.flags |= QUARK_HAL3_SUBMITTED_REAR_HD60;
                    if (high_rate_mode == quark_hd60::kLabOperationMode120)
                        submission.flags |= QUARK_HAL3_SUBMITTED_REAR_HD120;
                }
            }
        }
        if (high_rate_mode == quark_fhd60::kMode &&
                (submission.flags & QUARK_HAL3_SUBMITTED_REAR_FHD_VIDEO))
            submission.flags |= QUARK_HAL3_SUBMITTED_REAR_FHD60;
        static const bool short_video_wait = [] {
            char value[PROP_VALUE_MAX] = {};
            return __system_property_get("debug.quark.hal3.video_deadline", value) == 1 &&
                    value[0] == '1';
        }();
        const uint32_t direct_formats = QUARK_HAL3_SUBMITTED_REAR_HD60 |
                (short_video_wait ? QUARK_HAL3_SUBMITTED_REAR_VIDEO :
                        QUARK_HAL3_SUBMITTED_REAR_FHD_VIDEO);
        const bool direct = publish_fhd && (submission.flags & direct_formats) &&
                !(submission.flags & QUARK_HAL3_SUBMITTED_STILL);
        if (direct) {
            publish_fhd(submission.frame, submission.flags, backend_first_frame);
        } else {
            const char* path = "/data/misc/media/quark-submitted-frame.bin";
            const int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
            if (fd >= 0) {
                const ssize_t bytes = pwrite(fd, &submission, sizeof(submission), 0);
                close(fd);
                ALOGI("submitted_frame_media_path_v218 frame=%u bytes=%zd outputs=%u settings=%d",
                        submission.frame, bytes, r->num_output_buffers, r->settings != nullptr);
            } else {
                ALOGE("submitted_frame_media_path_v218 open_failed frame=%u errno=%d",
                        r->frame_number, errno);
            }
            if (publish_fhd) publish_fhd(0, 0, 0);
        }
    }
    camera3_capture_request_t native{};native.frame_number=r->frame_number;
    // repeat_settings_gate_v223: the framework intentionally sends null
    // settings for repeating requests. Replay the cached settings only when
    // the private backend has just been opened or reconfigured.
    native.settings=r->settings?r->settings:
            (c->facade && c->needs_settings ? c->last_settings : nullptr);
    if(!r->settings && c->facade && native.settings) {
        static std::atomic<unsigned> settings_reuse_trace{0};
        if(settings_reuse_trace.fetch_add(1)<16)
            ALOGI("frame_settings_v150 reused_cached_settings frame=%u metadata=%p",
                r->frame_number,native.settings);
    }
    if (uhd_snapshot) {
        native.settings = snapshot_settings.get();
        ALOGI("quark_hal3_uhd_snapshot_from_video frame=%u",r->frame_number);
    }
    native.num_output_buffers=buffers.size();native.output_buffers=buffers.data();
    const char* request_source=r->settings?"explicit":"absent";
    const char* backend_source=native.settings==r->settings?(native.settings?"same":"absent"):(native.settings==c->last_settings?"cached":"other");
    quark_audit_request_forward_v70(r->frame_number,request_source,r->settings,
        backend_source,native.settings);
    static std::atomic<unsigned> request_trace_count{0};
    const unsigned request_trace=request_trace_count.fetch_add(1);
    if(request_trace<48)ALOGI(
        "frame_flow_v104 submit frame=%u outputs=%u settings=%d backend_settings=%d\n",
        r->frame_number,native.num_output_buffers,r->settings!=nullptr,native.settings!=nullptr);
    if(request_trace<8) {
        for(size_t i=0;i<buffers.size();++i) {
            const auto& output=buffers[i];
            const native_handle_t* handle=output.buffer?*output.buffer:nullptr;
            const int flags=handle && handle->numInts>3?handle->data[3]:-1;
            std::printf("pool_request_v115 frame=%u index=%zu stream=%p channel=%p format=%#x size=%ux%u handle=%p fds=%d ints=%d private_flags=%d\n",
                r->frame_number,i,static_cast<void*>(output.stream),output.stream?output.stream->priv:nullptr,
                output.stream?output.stream->format:0,output.stream?output.stream->width:0,
                output.stream?output.stream->height:0,static_cast<const void*>(handle),
                handle?handle->numFds:-1,handle?handle->numInts:-1,flags);
        }
    }
    int32_t requested_fps_min=-1,requested_fps_max=-1;
    int64_t requested_exposure_ns=-1,requested_frame_duration_ns=-1;
    uint8_t requested_ae_mode=0xff;
    if(native.settings) {
        camera_metadata_ro_entry_t sensor_entry{};
        if(find_camera_metadata_ro_entry(native.settings,ANDROID_CONTROL_AE_TARGET_FPS_RANGE,&sensor_entry)==0 && sensor_entry.count>=2) {
            requested_fps_min=sensor_entry.data.i32[0];requested_fps_max=sensor_entry.data.i32[1];
        }
        if(find_camera_metadata_ro_entry(native.settings,ANDROID_SENSOR_EXPOSURE_TIME,&sensor_entry)==0 && sensor_entry.count)
            requested_exposure_ns=sensor_entry.data.i64[0];
        if(find_camera_metadata_ro_entry(native.settings,ANDROID_SENSOR_FRAME_DURATION,&sensor_entry)==0 && sensor_entry.count)
            requested_frame_duration_ns=sensor_entry.data.i64[0];
        if(find_camera_metadata_ro_entry(native.settings,ANDROID_CONTROL_AE_MODE,&sensor_entry)==0 && sensor_entry.count)
            requested_ae_mode=sensor_entry.data.u8[0];
    }
    if(request_trace<64)ALOGI(
        "frame_sensor_v144 request frame=%u fps=%d-%d ae_mode=%u exposure_ns=%lld frame_duration_ns=%lld settings=%d",
        r->frame_number,requested_fps_min,requested_fps_max,static_cast<unsigned>(requested_ae_mode),
        static_cast<long long>(requested_exposure_ns),static_cast<long long>(requested_frame_duration_ns),
        native.settings!=nullptr);
    std::unique_ptr<camera_metadata_t, decltype(&free_camera_metadata)> manual_settings(
            nullptr, free_camera_metadata);
    auto next_exposure = c->fullhd60_exposure;
    bool send_exposure = false;
    if (c->fhd60_sensor.active() && fhd_recording && !other_capture) {
        frame->meter_fullhd60_luma = r->frame_number % quark_fullhd60_ae::kUpdateInterval == 45;
        const auto* settings = r->settings ? r->settings : c->last_settings;
        camera_metadata_ro_entry_t ae{};
        camera_metadata_ro_entry_t lock{};
        const bool locked = settings && find_camera_metadata_ro_entry(settings,
                ANDROID_CONTROL_AE_LOCK, &lock) == 0 && lock.count == 1 && lock.data.u8[0];
        if (settings && find_camera_metadata_ro_entry(settings, ANDROID_CONTROL_AE_MODE, &ae) == 0 &&
                ae.count == 1 && ae.data.u8[0] == ANDROID_CONTROL_AE_MODE_ON &&
                ++c->fullhd60_warmup > quark_fhd60::kNativeWarmupFrames) {
            next_exposure = quark_fullhd60_ae::next_exposure(c->fullhd60_exposure, r->frame_number,
                    c->fullhd60_luma_sample.load(std::memory_order_acquire), locked);
            send_exposure = !c->fullhd60_exposure.active ||
                    next_exposure.changed_at != c->fullhd60_exposure.changed_at;
            if (send_exposure || native.settings) {
                manual_settings.reset(allocate_camera_metadata(get_camera_metadata_entry_count(settings) + 4,
                        get_camera_metadata_data_count(settings) + 32));
                auto* metadata = manual_settings.get();
                const auto set = [metadata](uint32_t tag, const void* value) {
                    camera_metadata_entry_t field{};
                    return find_camera_metadata_entry(metadata, tag, &field) == 0 ?
                            update_camera_metadata_entry(metadata, field.index, value, 1, nullptr) :
                            add_camera_metadata_entry(metadata, tag, value, 1);
                };
                const uint8_t off = 0;
                if (metadata && append_camera_metadata(metadata, settings) == 0 &&
                        set(ANDROID_CONTROL_AE_MODE, &off) == 0 && set(ANDROID_CONTROL_MODE, &off) == 0 &&
                        set(ANDROID_SENSOR_EXPOSURE_TIME, &next_exposure.time_ns) == 0 &&
                        set(ANDROID_SENSOR_SENSITIVITY, &next_exposure.gain) == 0) {
                    native.settings = metadata;
                    requested_ae_mode = ANDROID_CONTROL_AE_MODE_OFF;
                } else {
                    send_exposure = false;
                }
            }
        }
    }
    const camera_metadata_t* original_settings_v152=native.settings;
    camera_metadata_t* sanitized_settings_v152=nullptr;
    if(native.settings && requested_ae_mode!=ANDROID_CONTROL_AE_MODE_OFF &&
            requested_exposure_ns==0) {
        sanitized_settings_v152=clone_camera_metadata(native.settings);
        if(sanitized_settings_v152) {
            camera_metadata_ro_entry_t exposure_v152{};
            if(find_camera_metadata_ro_entry(sanitized_settings_v152,
                    ANDROID_SENSOR_EXPOSURE_TIME,&exposure_v152)==0 &&
                    exposure_v152.type==TYPE_INT64 && exposure_v152.count==1 &&
                    exposure_v152.data.i64[0]==0 &&
                    delete_camera_metadata_entry(sanitized_settings_v152,
                            exposure_v152.index)==0) {
                native.settings=sanitized_settings_v152;
                ALOGI("request_sanitize_v152 removed zero exposure in AE-on request frame=%u ae_mode=%u",
                        r->frame_number,static_cast<unsigned>(requested_ae_mode));
            } else {
                free_camera_metadata(sanitized_settings_v152);
                sanitized_settings_v152=nullptr;
            }
        }
    }

    const char* preview_fps_v196 =
            std::getenv("QUARK_HAL3_PREVIEW_FPS_30_V196_TEST");
    if (preview_fps_v196 && std::strcmp(preview_fps_v196, "1") == 0 &&
            native.settings && requested_ae_mode != ANDROID_CONTROL_AE_MODE_OFF &&
            requested_fps_min == 15 && requested_fps_max == 30) {
        if (!sanitized_settings_v152) {
            sanitized_settings_v152 = clone_camera_metadata(native.settings);
            if (sanitized_settings_v152)
                native.settings = sanitized_settings_v152;
        }
        if (sanitized_settings_v152) {
            camera_metadata_entry_t fps_v196{};
            const int32_t range_v196[] = {30, 30};
            if (find_camera_metadata_entry(sanitized_settings_v152,
                    ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &fps_v196) == 0 &&
                    update_camera_metadata_entry(sanitized_settings_v152,
                            fps_v196.index, range_v196, 2, nullptr) == 0) {
                ALOGI("quark_preview_fps_v196 frame=%u range=30-30 ae_mode=%u",
                        r->frame_number, static_cast<unsigned>(requested_ae_mode));
            }
        }
    }

    const char* preview_exposure_v197 =
            std::getenv("QUARK_HAL3_PREVIEW_FIXED_EXPOSURE_V197_TEST");
    // v220: bounded manual preview exposure while the legacy AE bridge
    // cannot maintain the requested HAL3 frame rate.
    if (preview_exposure_v197 &&
            std::strcmp(preview_exposure_v197, "1") == 0 &&
            native.settings && requested_ae_mode != ANDROID_CONTROL_AE_MODE_OFF &&
            requested_fps_min == 15 && requested_fps_max == 30) {
        if (!sanitized_settings_v152) {
            sanitized_settings_v152 = clone_camera_metadata(native.settings);
            if (sanitized_settings_v152)
                native.settings = sanitized_settings_v152;
        }
        if (sanitized_settings_v152) {
            const uint8_t ae_mode_v197 = ANDROID_CONTROL_AE_MODE_OFF;
            const int64_t exposure_v197 = 33333333LL;
            const int64_t duration_v197 = 33333333LL;
            // v225: compensate the dark ISO 400 preview without re-enabling the slow legacy AE bridge.
            // v226: Quark advertises sensitivity in the legacy 4..32 gain scale.
            const int32_t sensitivity_v197 = 32;

            auto replace_v197 = [&](uint32_t tag, const void* value,
                    size_t count) -> int {
                camera_metadata_entry_t entry{};
                if (find_camera_metadata_entry(sanitized_settings_v152,
                        tag, &entry) == 0) {
                    return update_camera_metadata_entry(sanitized_settings_v152,
                            entry.index, value, count, nullptr);
                }
                return add_camera_metadata_entry(sanitized_settings_v152,
                        tag, value, count);
            };

            const int rc_ae_v197 = replace_v197(ANDROID_CONTROL_AE_MODE,
                    &ae_mode_v197, 1);
            const int rc_exp_v197 = replace_v197(ANDROID_SENSOR_EXPOSURE_TIME,
                    &exposure_v197, 1);
            const int rc_dur_v197 = replace_v197(ANDROID_SENSOR_FRAME_DURATION,
                    &duration_v197, 1);
            const int rc_iso_v197 = replace_v197(ANDROID_SENSOR_SENSITIVITY,
                    &sensitivity_v197, 1);
            ALOGI("quark_preview_exposure_v197 frame=%u ae=off exposure_ns=%lld "
                    "duration_ns=%lld iso=%d rc=%d/%d/%d/%d",
                    r->frame_number,
                    static_cast<long long>(exposure_v197),
                    static_cast<long long>(duration_v197), sensitivity_v197,
                    rc_ae_v197, rc_exp_v197, rc_dur_v197, rc_iso_v197);
        }
    }

    const auto native_request_began=std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> guard(c->lock);
        frame->native_started=native_request_began;
        frame->native_started_valid=true;
    }
    if(request_trace<64)ALOGI("frame_timing_v143 native_enter frame=%u outputs=%u",
        r->frame_number,native.num_output_buffers);
    // The legacy encoder can program a rotated JPEG with zero input dimensions.
    // Keep this 1920x1080 front-camera capture in sensor orientation for this test.
    const bool front_jpeg = c->front_facing && native.settings &&
            std::any_of(buffers.begin(), buffers.end(), [](const auto& buffer) {
                const auto* stream = buffer.stream;
                return stream && stream->format == HAL_PIXEL_FORMAT_BLOB &&
                        stream->width == 1920 && stream->height == 1080;
            });
    const auto* settings_before_front_jpeg = native.settings;
    camera_metadata_t* front_jpeg_settings = nullptr;
    if (front_jpeg) {
        camera_metadata_ro_entry_t orientation{};
        camera_metadata_ro_entry_t thumbnail{};
        const bool clear_orientation = find_camera_metadata_ro_entry(native.settings,
                ANDROID_JPEG_ORIENTATION, &orientation) == 0 &&
                orientation.type == TYPE_INT32 && orientation.count == 1 &&
                orientation.data.i32[0] != 0;
        const bool clear_thumbnail = find_camera_metadata_ro_entry(native.settings,
                ANDROID_JPEG_THUMBNAIL_SIZE, &thumbnail) == 0 &&
                thumbnail.type == TYPE_INT32 && thumbnail.count == 2 &&
                (thumbnail.data.i32[0] != 0 || thumbnail.data.i32[1] != 0);
        if (clear_orientation || clear_thumbnail) {
            front_jpeg_settings = clone_camera_metadata(native.settings);
            const int32_t zero[2] = {};
            if (front_jpeg_settings &&
                    (!clear_orientation || update_camera_metadata_entry(front_jpeg_settings,
                            orientation.index, zero, 1, nullptr) == 0) &&
                    (!clear_thumbnail || update_camera_metadata_entry(front_jpeg_settings,
                            thumbnail.index, zero, 2, nullptr) == 0)) {
                native.settings = front_jpeg_settings;
                ALOGI("quark_hal3_front_jpeg_metadata rotation_cleared=%d thumbnail_cleared=%d",
                        clear_orientation, clear_thumbnail);
            }
        }
    }
    atrace_begin(ATRACE_TAG_CAMERA, "QuarkHAL3 native capture request");
    const int rc=c->native->process_capture_request(c->backend,&native);
    atrace_end(ATRACE_TAG_CAMERA);
    if (front_jpeg_settings) {
        native.settings = settings_before_front_jpeg;
        free_camera_metadata(front_jpeg_settings);
    }
    if(sanitized_settings_v152) {
        native.settings=original_settings_v152;
        free_camera_metadata(sanitized_settings_v152);
    }

    const auto native_request_ended=std::chrono::steady_clock::now();
    const double native_request_ms=std::chrono::duration<double,std::milli>(
        native_request_ended-native_request_began).count();
    unsigned callbacks_during_native=0,total_result_callbacks=0;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        frame->native_returned=native_request_ended;
        frame->native_returned_valid=true;
        callbacks_during_native=frame->callbacks_during_native;
        total_result_callbacks=frame->result_callbacks;
    }
    if(request_trace<64)ALOGI(
        "frame_timing_v143 native_return frame=%u rc=%d elapsed_ms=%.3f callbacks_during_native=%u total_callbacks=%u",
        r->frame_number,rc,native_request_ms,callbacks_during_native,total_result_callbacks);
    if(rc!=0 || native_request_ms>=100.0) {
        ALOGI("video_flow_v132 request frame=%u outputs=%u settings=%d backend_settings=%d rc=%d elapsed_ms=%.3f",
            r->frame_number,native.num_output_buffers,r->settings!=nullptr,
            native.settings!=nullptr,rc,native_request_ms);
        for(unsigned i=0;i<r->num_output_buffers;++i) {
            const auto& output=r->output_buffers[i];
            const native_handle_t* handle=output.buffer?*output.buffer:nullptr;
            const int flags=handle && handle->numInts>3?handle->data[3]:-1;
            ALOGI("video_flow_v132 output frame=%u index=%u public_fmt=%#x size=%ux%u usage=%#llx channel=%p private_flags=%#x",
                r->frame_number,i,output.stream?output.stream->format:0,
                output.stream?output.stream->width:0,output.stream?output.stream->height:0,
                static_cast<unsigned long long>(output.stream?output.stream->usage:0),
                output.stream?output.stream->priv:nullptr,flags);
        }
    }
    if(request_trace<48)ALOGI(
        "frame_flow_v104 return frame=%u rc=%d\n",r->frame_number,rc);
    guard.lock();--c->processing;
    if (!rc && send_exposure && c->fhd60_sensor.send(r->frame_number,
            next_exposure.time_ns, next_exposure.gain))
        c->fullhd60_exposure = next_exposure;
    if (rc && uhd_snapshot) c->uhd_jpeg_in_flight=false;
    if(rc) {
        c->cpp_fhd_recording.reset();
        rollback();c->frames.erase(r->frame_number);c->metadata_pending.erase(r->frame_number);
    }
    else if(c->facade) {
        c->needs_settings=false;
        if(remembered) {
            if(c->last_settings)free_camera_metadata(c->last_settings);
            c->last_settings=remembered;remembered=nullptr;
        }
    }
    guard.unlock();c->wake.notify_all();
    if(remembered)free_camera_metadata(remembered);
    if(!rc)for(size_t i=0;i<acquire_fences.size();++i) {
        bool duplicate=false;for(size_t j=0;j<i;++j) if(acquire_fences[j]==acquire_fences[i]) duplicate=true;
        if(!duplicate) ::close(acquire_fences[i]);
    }
    return rc;
}
inline void dump(const camera3_device_t* d,int fd) {auto* c=context(d);if(!c)return;
    std::unique_lock<std::mutex> lifecycle(c->backend_lifecycle,std::try_to_lock);
    if(lifecycle.owns_lock() && c->native && c->backend && c->native->dump)c->native->dump(c->backend,fd);}
// Experimental bounded drain: allow accepted native captures to finish,
// cancel arrivals during flush, then rebuild the legacy backend while the
// public device stays stable. Never close hardware with an active submit.
inline int drain_flush_v52(const camera3_device_t* d,Context* c) {
    const auto began=std::chrono::steady_clock::now();
    const auto drain_deadline=began+std::chrono::milliseconds(750);
    const auto total_deadline=began+std::chrono::milliseconds(1000);
    std::unique_lock<std::mutex> guard(c->lock);
    if(c->flushing || c->closing || c->configuration_failed)return -EBUSY;
    c->flushing=true;c->flush_owner=std::this_thread::get_id();c->flush_streams.clear();
    if (c->hd120_slot_waiters) c->wake.notify_all();
    for(auto& pool:c->pools)c->flush_streams.push_back(pool->stream);
    const unsigned outstanding=c->frames.size(),late_before=c->late_cancelled;
    auto drained=[&]{return c->frames.empty() && c->metadata_pending.empty() &&
        c->processing==0 && c->callbacks==0 && c->cancel_callbacks==0 && !c->hd120_slot_waiters;};
    int result=0;
    if(!c->wake.wait_until(guard,drain_deadline,drained))result=-ETIMEDOUT;
    std::vector<camera3_stream_t*> streams=c->flush_streams;
    if (c->video_snapshot) streams.push_back(c->video_snapshot);
    guard.unlock();
    // Once every accepted request, buffer and callback is drained, flush is
    // complete. Keep the configuration/backend alive; reset is not required.
    if(result==0 && !streams.empty() && !c->idle_flush_v64) {
        camera3_stream_configuration_t config{};config.num_streams=streams.size();config.streams=streams.data();
        if (c->hd60_scope.active()) config.operation_mode = c->high_rate_operation_mode;
        result=configure(d,&config);
    }
    guard.lock();
    if(result==0 && !c->wake.wait_until(guard,total_deadline,drained))result=-ETIMEDOUT;
    const double elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
    if(result==0 && elapsed>1000)result=-ETIMEDOUT;
    if(result==0)++c->flushes;else if(result==-ETIMEDOUT)++c->drain_timeouts;
    std::printf("drain_flush_v52 result=%d initial_pending=%u remaining=%zu metadata=%zu processing=%u callbacks=%u late_cancelled=%u elapsed_ms=%.3f\n",
        result,outstanding,c->frames.size(),c->metadata_pending.size(),c->processing,
        c->callbacks+c->cancel_callbacks,c->late_cancelled-late_before,elapsed);
    c->flushing=false;c->flush_owner=std::thread::id{};c->flush_streams.clear();
    guard.unlock();c->wake.notify_all();return result;
}
inline int flush(const camera3_device_t* d) {
    auto* c=context(d);if(!c || !c->native || !c->backend)return -ENODEV;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        c->cpp_fhd_recording.reset();
    }
    const quark_front_scope::Signal front_stop(c->front_facing, QUARK_FRONT_AXI_SCOPE);
    if(c->facade && c->drain_flush_enabled)return drain_flush_v52(d,c);
    if(c->facade) {
        std::vector<camera3_stream_t*> streams;
        {
            std::lock_guard<std::mutex> guard(c->lock);
            if(!c->frames.empty() || c->processing)return -EBUSY;
            for(auto& p:c->pools)streams.push_back(p->stream);
        }
        if(streams.empty())return 0;
        camera3_stream_configuration_t configuration{};
        configuration.num_streams=streams.size();configuration.streams=streams.data();
        const int result=configure(d,&configuration);
        if(result==0)++c->flushes;
        std::printf("device_facade_v48 idle_flush_reset=%d direct_resume_ready=%d\n",result,result==0);
        return result;
    }
    if(!c->native->flush)return -ENOSYS;
    {std::lock_guard<std::mutex> guard(c->lock);if(!c->frames.empty() || c->processing)return -EBUSY;c->flushed=true;}
    if(c->barrier)c->barrier();
    const int result=c->native->flush(c->backend);if(result==0)++c->flushes;return result;
}
inline bool install(camera3_device_t* d,const camera_metadata_t* metadata,void (*barrier)(),void (*resume)()=nullptr) {
    const char* flag=std::getenv("QUARK_HAL3_POOL_ADAPTER_TEST");
    if(!flag || std::strcmp(flag,"1")!=0)return true;
    if(active || !d || !d->ops || !d->ops->initialize || !d->ops->configure_streams ||
        !d->ops->register_stream_buffers || !d->ops->process_capture_request || !d->ops->construct_default_request_settings)return false;
    active.reset(new Context);auto* c=active.get();
    c->template_defaults_enabled=quark_template_defaults_enabled_v54();
    const char* preflight=std::getenv("QUARK_HAL3_STREAM_PREFLIGHT_TEST");
    c->stream_preflight_v67=preflight && std::strcmp(preflight,"1")==0;
    if(c->template_defaults_enabled || c->stream_preflight_v67) {
        c->template_characteristics=metadata?clone_camera_metadata(metadata):nullptr;
        if(!c->template_characteristics){active.reset();return false;}
    }
    const char* drain=std::getenv("QUARK_HAL3_DRAIN_FLUSH_TEST");
    c->drain_flush_enabled=drain && std::strcmp(drain,"1")==0;
    c->result_policy_enabled=quark_result_policy_enabled_v56();
    const char* usage_bridge=std::getenv("QUARK_HAL3_CONSUMER_USAGE_TEST");
    c->consumer_usage_bridge=usage_bridge && std::strcmp(usage_bridge,"1")==0;
    const char* handoff=std::getenv("QUARK_HAL3_CONFIGURE_HANDOFF_TEST");
    c->configure_handoff=handoff && std::strcmp(handoff,"1")==0;
    const char* cpu_video=std::getenv("QUARK_HAL3_CPU_VIDEO_POOL_TEST");
    c->cpu_video_pool=cpu_video && std::strcmp(cpu_video,"1")==0;
    if(((c->result_policy_enabled || c->configure_handoff) && !c->drain_flush_enabled) ||
            (c->cpu_video_pool && !c->consumer_usage_bridge)){active.reset();return false;}
    const char* idle_flush=std::getenv("QUARK_HAL3_IDLE_FLUSH_TEST");
    c->idle_flush_v64=idle_flush && std::strcmp(idle_flush,"1")==0;
    if(c->idle_flush_v64 && !c->drain_flush_enabled){active.reset();return false;}
    const char* triple=std::getenv("QUARK_HAL3_THREE_STREAMS_TEST");
    c->three_streams_v65=triple && std::strcmp(triple,"1")==0;
    if(c->three_streams_v65 && !c->drain_flush_enabled){active.reset();return false;}
    const char* multi_ready=std::getenv("QUARK_HAL3_MULTI_PIPE_READY_TEST");
    c->multi_pipe_ready_v66=multi_ready && std::strcmp(multi_ready,"1")==0;
    if(c->multi_pipe_ready_v66 && !c->three_streams_v65){active.reset();return false;}
    const char* close_errors=std::getenv("QUARK_HAL3_CLOSE_ERROR_LEDGER_TEST");
    c->close_errors_enabled=c->drain_flush_enabled && close_errors && std::strcmp(close_errors,"1")==0;
    c->device=d;c->backend=d;c->native=d->ops;c->barrier=barrier;c->resume=resume;
    const char* lifecycle=std::getenv("QUARK_HAL3_RECONFIGURE_TEST");
    c->reconfigure_enabled=lifecycle && std::strcmp(lifecycle,"1")==0;
    const char* import_flag=std::getenv("QUARK_HAL3_IMPORT_CLIENT_BUFFERS_TEST");
    c->import_clients=import_flag && std::strcmp(import_flag,"1")==0;
    const char* async_flag=std::getenv("QUARK_HAL3_ASYNC_IMPORT_TEST");
    c->async_import=async_flag && std::strcmp(async_flag,"1")==0;
    camera_metadata_ro_entry entry{};
    if(metadata && find_camera_metadata_ro_entry(metadata,ANDROID_JPEG_MAX_SIZE,&entry)==0 && entry.count==1 &&
        entry.data.i32[0]>0 && entry.data.i32[0]<=64*1024*1024)c->jpeg_capacity=entry.data.i32[0];
    camera_metadata_ro_entry_t facing{};
    c->front_facing = metadata &&
            find_camera_metadata_ro_entry(metadata, ANDROID_LENS_FACING, &facing) == 0 &&
            facing.type == TYPE_BYTE && facing.count == 1 &&
            facing.data.u8[0] == ANDROID_LENS_FACING_FRONT;
    setenv("QUARK_HAL3_FRONT_JPEG_GEOMETRY", c->front_facing ? "1" : "0", 1);
    c->proxy.owner=c;c->proxy.ops.process_capture_result=result_callback;c->proxy.ops.notify=notify_callback;
    c->ops.initialize=initialize;c->ops.configure_streams=configure;c->ops.register_stream_buffers=register_buffers;
    c->ops.construct_default_request_settings=settings;c->ops.process_capture_request=request;c->ops.dump=dump;c->ops.flush=flush;
    d->ops=&c->ops;
    std::puts("pool_adapter_v44 installed=1 advertised_api=3.0 external_registration=unnecessary");return true;
}
inline bool install_facade(camera3_device_t* device,camera3_device_t* backend,
        const camera_metadata_t* metadata,void (*barrier)(),void (*resume)(),
        int (*reopen)(camera3_device_t**)) {
    const char* pool=std::getenv("QUARK_HAL3_POOL_ADAPTER_TEST");
    if(!pool || std::strcmp(pool,"1")!=0 || !device || !backend || !reopen || !backend->common.close)return false;
    if(!install(device,metadata,barrier,resume) || !active)return false;
    active->backend=backend;active->facade=true;active->needs_settings=true;
    active->reopen_backend=reopen;active->reconfigure_enabled=true;
    // HAL 3.2 clients do not call register_stream_buffers. The private 3.0
    // backend still registers its internally allocated buffers in configure().
    active->ops.register_stream_buffers=nullptr;
    std::puts("device_facade_v48 installed=1 backend_api=3.0 public_api=3.2");return true;
}
inline bool is_facade(const camera3_device_t* d) {auto* c=context(d);return c && c->facade;}
// Only after successful native close: DMA/callback producers have stopped.
// This is close-time ownership repair, not an implementation of busy flush.
inline unsigned return_pending_after_teardown_v50(Context* c) {
    const char* flag=std::getenv("QUARK_HAL3_CLOSE_RETURN_BUFFERS_TEST");
    if(!flag || std::strcmp(flag,"1")!=0 || !c)return 0;
    std::vector<Job> pending;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        if(!c->closing || c->processing || c->backend || c->native)return 0;
        for(auto& entry:c->frames)for(unsigned i=0;i<entry.second->outputs.size();++i) {
            auto& out=entry.second->outputs[i];
            if(out.completed)continue;
            out.queued=true;pending.push_back(Job{entry.second,i,-1,false});
        }
    }
    unsigned returned=0;
    for(const auto& job:pending) {
        Pool* pool=c->pool(job.frame->outputs[job.output].pool_stream());
        if(!pool)continue;
        deliver(c,pool,job,false);++returned;
    }
    std::printf("close_cleanup_v50 returned_error_buffers=%u\n",returned);
    return returned;
}
// Native close has joined callback producers; workers are already joined.
// Notify complete failure only if no results/ERROR_BUFFER were sent. Otherwise
// resolve missing metadata with ERROR_RESULT and keep per-buffer error reports.
inline void finish_close_errors_v53(Context* c) {
    if(!c || !c->close_errors_enabled)return;
    std::vector<std::pair<uint32_t,int>> errors;
    std::vector<std::pair<Pool*,Job>> deferred;
    {
        std::lock_guard<std::mutex> guard(c->lock);
        if(!c->closing || c->backend || c->native || c->processing || c->callbacks || c->cancel_callbacks)return;
        for(uint32_t frame:c->metadata_pending) {
            const bool complete_failure=c->results_started.count(frame)==0;
            const int code=complete_failure?CAMERA3_MSG_ERROR_REQUEST:CAMERA3_MSG_ERROR_RESULT;
            if(complete_failure) {
                ++c->close_request_errors;c->request_errors.insert(frame);
                auto found=c->frames.find(frame);if(found!=c->frames.end())found->second->request_failed.store(true);
            } else ++c->close_result_errors;
            errors.push_back({frame,code});
        }
        c->metadata_pending.clear();c->results_started.clear();deferred.swap(c->deferred_close);
        c->close_deferred+=deferred.size();
    }
    for(const auto& item:errors) {
        camera3_notify_msg_t error{};error.type=CAMERA3_MSG_ERROR;
        error.message.error.frame_number=item.first;error.message.error.error_code=item.second;
        c->client->notify(c->client,&error);
    }
    for(const auto& item:deferred)deliver(c,item.first,item.second,false);
    std::printf("close_ledger_v53 requests=%u results=%u deferred=%u\n",
        c->close_request_errors,c->close_result_errors,c->close_deferred);
}
inline int close_backend(camera3_device_t* d) {
    auto* c=context(d);if(!c || !c->facade)return -EINVAL;
    std::lock_guard<std::mutex> lifecycle(c->backend_lifecycle);
    const quark_front_scope::Signal front_stop(c->front_facing, QUARK_FRONT_AXI_SCOPE);
    const int result=c->backend && c->backend->common.close?c->backend->common.close(&c->backend->common):0;
    c->front_sensor_timing.reset();
    c->hd60_scope.reset();
    c->fhd60_sensor.reset();
    c->photo_cds.reset();
    c->backend=nullptr;c->native=nullptr;
    if(result==0) {finish_close_errors_v53(c);return_pending_after_teardown_v50(c);}
    return result;
}
inline void before_close(camera3_device_t* d) {
    auto* c=context(d);if(!c)return;
    {
        std::unique_lock<std::mutex> guard(c->lock);
        c->closing=true;c->stopping=true;c->cpp_fhd_recording.reset();
        if (c->hd120_slot_waiters) {
            c->wake.notify_all();
            c->wake.wait(guard, [&] { return c->hd120_slot_waiters == 0; });
        }
    }
    c->wake.notify_all();for(auto& p:c->pools)if(p->worker.joinable())p->worker.join();
    if(c->uhd_jpeg_worker.joinable())c->uhd_jpeg_worker.join();
    if(!c->facade)d->ops=c->native;
}
inline void after_close() {
    if(active)std::printf("idle_flush_v64 enabled=%d flushes=%u reopens=%u\n",active->idle_flush_v64,active->flushes,active->reopens);
    if(active)std::printf("stream_preflight_v67 enabled=%d\n",active->stream_preflight_v67);
    if(active)std::printf("multi_ready_v66 enabled=%d\n",active->multi_pipe_ready_v66);
    if(active)std::printf("three_streams_v65 enabled=%d\n",active->three_streams_v65);
    if(active)std::printf("handoff_v60 summary enabled=%d waits=%u waiters=%u timeouts=%u cpu_video=%d pools=%u\n",
        active->configure_handoff,active->handoff_waits,active->handoff_waiters,active->handoff_timeouts,
        active->cpu_video_pool,active->cpu_video_pools);
    if(active)std::printf("result_policy_v56 summary enabled=%d filtered=%u dropped=%u rejected=%u\n",
        active->result_policy_enabled,active->filtered_results,active->dropped_result_fields,active->rejected_results);
    if(active)std::printf("close_ledger_v53 summary enabled=%d deferred_pending=%zu progress_pending=%zu\n",
        active->close_errors_enabled,active->deferred_close.size(),active->results_started.size());
    if(active)std::printf("drain_flush_v52 summary enabled=%d metadata_pending=%zu callbacks=%u late_cancelled=%u timeouts=%u\n",
        active->drain_flush_enabled,active->metadata_pending.size(),active->callbacks+active->cancel_callbacks,
        active->late_cancelled,active->drain_timeouts);
    if(active)std::printf("device_facade_v48 summary enabled=%d reopens=%u processing=%u\n",
        active->facade,active->reopens,active->processing);
    if(active)for(size_t i=0;i<active->pools.size();++i) {
        const auto& p=active->pools[i];
        std::printf("pool_perf_v46 stream=%zu imports=%u average_import_ms=%.3f copies=%u average_copy_ms=%.3f\n",
            i,p->imports,p->imports?p->import_ns/1000000.0/p->imports:0.0,
            p->copies,p->copies?p->copy_ns/1000000.0/p->copies:0.0);
    }
    if(active)std::printf("pool_lifecycle_v46 summary configurations=%u flushes=%u retired=%zu failed=%d\n",
        active->configurations,active->flushes,active->retired_pools.size(),active->configuration_failed);
    if(active)std::printf("pool_import_v45 enabled=%d imported=%u\n",active->import_clients,active->imported_count);
    if(active)std::printf("pool_adapter_v44 summary copied=%u failed=%u pending=%zu\n",active->copied,active->failed,active->frames.size());
    active.reset();
}
} // namespace quark_pool_v44
