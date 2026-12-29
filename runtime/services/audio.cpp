// Sound output (audout:u), microphones (audin:u) and the changes of sound devices (audren:u). FC 26 mixes its own sound and hands over
// finished PCM. The output uses up the buffers at the speed of the sound and gives them back, as the console does, but nothing is
// audible yet: the host's sound is milestone 9. Commands and layouts: switchbrew's Audio_services; results: its Error_codes.
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "answer.hpp"

namespace {
constexpr uint32_t error(uint32_t what) { return 153 | what << 9; }
constexpr uint32_t kNotFound = error(1), kInvalidRate = error(3), kTooMany = error(8), kInvalidChannels = error(10), kNotSupported = error(513);
constexpr uint32_t kRate = 48000, kPcm16 = 2;
constexpr size_t kBuffers = 32;  // that the game may have handed over and not taken back
constexpr char kName[] = "DeviceOut";

using Clock = std::chrono::steady_clock;

class Output {
public:
    explicit Output(uint32_t channels) : channels_(channels) {
        uint32_t writable;
        released_event_ = kernel_create_event_pair(&writable, &readable);
        thread_ = std::thread([this] { run(); });
    }
    ~Output() {
        { std::lock_guard l(lock_); quit_ = true; }
        changed_.notify_all();
        thread_.join();
    }

    uint32_t readable;  // the handle of the event for "a buffer is free again"
    float volume = 1;

    void start() {
        std::lock_guard l(lock_);
        if (!playing_) playing_ = true, front_ends_ = Clock::now() + (waiting_.empty() ? Clock::duration::zero() : waiting_.front().length);
        changed_.notify_all();
    }
    void stop() {  // gives every buffer back
        std::lock_guard l(lock_);
        playing_ = false;
        if (waiting_.empty()) return;
        while (!waiting_.empty()) release();
        signal();
    }
    uint32_t append(uint64_t tag, uint64_t bytes) {
        std::lock_guard l(lock_);
        if (waiting_.size() + released_.size() >= kBuffers) return kTooMany;
        const uint64_t frames = bytes / (2 * channels_);
        const Buffer b = {tag, frames, std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(frames * 1'000'000'000 / kRate))};
        if (waiting_.empty()) front_ends_ = Clock::now() + b.length;
        waiting_.push_back(b);
        changed_.notify_all();
        return 0;
    }
    uint32_t take(uint64_t *tags, size_t room) {
        std::lock_guard l(lock_);
        uint32_t n = 0;
        for (; n < room && !released_.empty(); n++) tags[n] = released_.front(), released_.pop_front();
        return n;
    }
    bool contains(uint64_t tag) {
        std::lock_guard l(lock_);
        for (const Buffer &b : waiting_) if (b.tag == tag) return true;
        return false;
    }
    bool playing() { std::lock_guard l(lock_); return playing_; }
    uint32_t count() { std::lock_guard l(lock_); return uint32_t(waiting_.size()); }
    uint64_t played() { std::lock_guard l(lock_); return played_; }

private:
    struct Buffer { uint64_t tag, frames; Clock::duration length; };

    void release() {
        released_.push_back(waiting_.front().tag);
        waiting_.pop_front();
    }
    void signal() {
        pthread_mutex_lock(&g_klock);
        kernel_signal(released_event_);
        pthread_mutex_unlock(&g_klock);
    }
    void run() {
        std::unique_lock l(lock_);
        while (!quit_) {
            if (!playing_ || waiting_.empty()) {
                changed_.wait(l);
            } else if (Clock::now() < front_ends_) {
                changed_.wait_until(l, Clock::time_point(front_ends_));
            } else {
                played_ += waiting_.front().frames;
                release();
                if (!waiting_.empty()) front_ends_ += waiting_.front().length;  // (from the end of the last one: no drift)
                signal();
            }
        }
    }

    const uint32_t channels_;
    KEvent *released_event_;
    std::mutex lock_;
    std::condition_variable changed_;
    std::deque<Buffer> waiting_;
    std::deque<uint64_t> released_;
    Clock::time_point front_ends_;
    uint64_t played_ = 0;
    bool playing_ = false, quit_ = false;
    std::thread thread_;
};

void output(Service *s, IpcReq *req, IpcResp *resp) {
    auto *o = static_cast<Output *>(s->state);
    switch (req->cmd) {
    case 0: out(resp, 0, uint32_t(!o->playing())); break;  // GetAudioOutState: 0 started, 1 stopped
    case 1: o->start(); break;
    case 2: o->stop(); break;
    case 3: case 7: {  // AppendAudioOutBuffer(tag) <- {next, samples, capacity, size, offset}
        const IpcBuf *b = in_buf(req, 0);
        if (!b || b->size < 0x28) FATAL("IAudioOut command %u: no description of the buffer\n", req->cmd);
        resp->result = o->append(in<uint64_t>(req, 0), LD64(b->addr + 0x18));
        break;
    }
    case 4: resp->copy_handles[resp->ncopy++] = o->readable; break;  // RegisterBufferEvent
    case 5: case 8: {  // GetReleasedAudioOutBuffers -> tags, count
        const IpcBuf *b = out_buf(req, 0);
        const uint64_t size = b ? b->size : 0;
        if (size) std::memset(host(b), 0, size);  // (the SDK reads the first tag also when there is none)
        out(resp, 0, size ? o->take(reinterpret_cast<uint64_t *>(b->addr), size / 8) : 0u);
        break;
    }
    case 6: out(resp, 0, uint8_t(o->contains(in<uint64_t>(req, 0)))); break;
    case 9: out(resp, 0, o->count()); break;
    case 10: out(resp, 0, o->played()); break;
    case 12: o->volume = in<float>(req, 0); break;
    case 13: out(resp, 0, o->volume); break;
    default: FATAL("IAudioOut command %u, which the runtime does not have yet\n", req->cmd);
    }
}

void write_name(const IpcReq *req) {
    const IpcBuf *b = out_buf(const_cast<IpcReq *>(req), 0);
    if (!b || !b->size) return;
    std::memset(host(b), 0, b->size);
    std::memcpy(host(b), kName, b->size < sizeof kName ? b->size - 1 : sizeof kName);
}

void outputs(Service *, IpcReq *req, IpcResp *resp) {
    switch (req->cmd) {
    case 0: case 2:  // ListAudioOuts: names of 0x100 bytes
        write_name(req);
        out(resp, 0, uint32_t(1));
        break;
    case 1: case 3: {  // OpenAudioOut(rate, channels) -> rate, channels, format, state
        const uint32_t rate = in<uint32_t>(req, 0), wanted = in<uint16_t>(req, 4), channels = wanted ? wanted : 2;
        if (rate && rate != kRate) resp->result = kInvalidRate;
        else if (channels != 2 && channels != 6) resp->result = kInvalidChannels;
        if (resp->result) {
            LOG("[audio] an output with %u Hz and %u channels was refused\n", rate, channels);
            break;
        }
        write_name(req);
        out(resp, 0, kRate), out(resp, 4, channels), out(resp, 8, kPcm16), out(resp, 12, uint32_t(1));
        Service *s = service_new("IAudioOut", output, new Output(channels));
        s->on_close = [](Service *gone) { delete static_cast<Output *>(gone->state); gone->state = nullptr; };
        ipc_return_object(resp, s);
        LOG("[audio] an output was opened: %u Hz, %u channels (silent for now)\n", kRate, channels);
        break;
    }
    default: FATAL("audout:u command %u, which the runtime does not have yet\n", req->cmd);
    }
}

void inputs(Service *, IpcReq *req, IpcResp *resp) {  // a console with no microphone attached
    switch (req->cmd) {
    case 0: case 2: case 4: out(resp, 0, uint32_t(0)); break;  // ListAudioIns
    case 1: case 3: case 5:                                    // OpenAudioIn
        LOG("[audio] a microphone was asked for: there is none\n");
        resp->result = kNotFound;
        break;
    default: FATAL("audin:u command %u, which the runtime does not have yet\n", req->cmd);
    }
}

void device(Service *, IpcReq *req, IpcResp *resp) {
    // Acquire/ReleaseAudio(In|Out)putDeviceNotification: the first Switch answers these with an error only; which one is assumed.
    if (req->cmd >= 15 && req->cmd <= 18) resp->result = kNotSupported;
    else FATAL("IAudioDevice command %u, which the runtime does not have yet\n", req->cmd);
}

void renderers(Service *, IpcReq *req, IpcResp *resp) {
    if (req->cmd == 2 || req->cmd == 4) ipc_return_object(resp, service_new("IAudioDevice", device, nullptr));  // GetAudioDeviceService
    else FATAL("audren:u command %u: the game was not known to use the audio renderer\n", req->cmd);
}
}  // namespace

extern "C" {
SERVICE("audout:u", audout_u) { outputs(s, req, resp); }
SERVICE("audin:u", audin_u) { inputs(s, req, resp); }
SERVICE("audren:u", audren_u) { renderers(s, req, resp); }
}
