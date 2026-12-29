// hwopus: the console's Opus decoder. The packets are decoded by the host's libopus (BSD licence), which is loaded when the game first asks.
// Commands and layouts: switchbrew's Audio_services and libnx's hwopus.h. What those leave open, as assumed here:
//  - the parameters of the "ExEx" commands are those of the "Ex" ones;
//  - the number of bytes used up includes the eight of the header.
// A header may hold the coder's state after the packet ("final range"): it is compared, so a wrongly decoded packet does not go unnoticed.
#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <mutex>

#include "answer.hpp"

namespace {
constexpr uint32_t error(uint32_t what) { return 111 | what << 9; }
constexpr uint32_t kTooShort = error(3), kBadPacket = error(133), kInvalidStreams = error(1000), kInvalidRate = error(1001), kInvalidChannels = error(1002);
constexpr int kReset = 4028, kFinalRange = 4031;  // OPUS_RESET_STATE, OPUS_GET_FINAL_RANGE

struct Library {
    int32_t (*size)(int streams, int coupled);
    void *(*create)(int32_t rate, int channels, int streams, int coupled, const uint8_t *mapping, int *error);
    int (*decode)(void *, const uint8_t *, int32_t, int16_t *, int frame, int fec);
    int (*control)(void *, int, ...);
    void (*destroy)(void *);
};
const Library &library() {
    static Library l;
    static std::once_flag once;
    std::call_once(once, [] {
        void *h = dlopen("libopus.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!h) FATAL("the game decodes sound, and libopus.so.0 is missing (package libopus0)\n");
        const auto get = [&](auto &f, const char *name) {
            f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(h, name));
            if (!f) FATAL("libopus has no %s\n", name);
        };
        get(l.size, "opus_multistream_decoder_get_size"), get(l.create, "opus_multistream_decoder_create"), get(l.decode, "opus_multistream_decode");
        get(l.control, "opus_multistream_decoder_ctl"), get(l.destroy, "opus_multistream_decoder_destroy");
    });
    return l;
}

struct Parameters {
    int32_t rate = 0, channels = 0, streams = 1, coupled = 0;
    uint8_t mapping[256] = {0, 1};
    uint32_t wrong() const {
        if (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) return kInvalidRate;
        if (channels < 1 || channels > 255) return kInvalidChannels;
        return streams < 1 || coupled < 0 || coupled > streams || streams + coupled > 255 ? kInvalidStreams : 0;
    }
};
Parameters one_stream(const IpcReq *req) {
    Parameters p;
    p.rate = in<int32_t>(req, 0), p.channels = in<int32_t>(req, 4), p.coupled = p.channels == 2;
    if (p.channels > 2) p.channels = 0;
    return p;
}
Parameters many_streams(IpcReq *req, bool ex) {  // (ex: "large frames" and padding stand before the mapping)
    const IpcBuf *b = in_buf(req, 0);
    const uint64_t at = ex ? 0x18 : 0x10;
    if (!b || b->size < at + 0x100) FATAL("hwopus command %u: parameters of %llu bytes\n", req->cmd, b ? (unsigned long long)b->size : 0ull);
    Parameters p;
    std::memcpy(&p.rate, host(b), 16), std::memcpy(p.mapping, host(b) + at, 256);
    return p;
}

struct Decoder {
    void *state;
    Parameters is;
    unsigned packets = 0, different = 0;
};

void decode(Decoder &d, IpcReq *req, IpcResp *resp, bool reset, bool timed) {
    const IpcBuf *from = in_buf(req, 0), *to = out_buf(req, 0);
    const uint8_t *p = from ? host(from) : nullptr;
    if (!p || from->size < 8 || !to) { resp->result = kTooShort; return; }
    const auto big = [&](int at) { return uint32_t(p[at]) << 24 | p[at + 1] << 16 | p[at + 2] << 8 | p[at + 3]; };
    const uint32_t size = big(0), range = big(4);
    if (size > from->size - 8) {
        LOG("[opus] a packet of %u bytes in a buffer of %llu\n", size, (unsigned long long)from->size);
        resp->result = kTooShort;
        return;
    }
    const auto since = std::chrono::steady_clock::now();
    const Library &l = library();
    if (reset) l.control(d.state, kReset);
    const uint64_t room = std::min<uint64_t>(to->size / (2 * d.is.channels), d.is.rate * 120 / 1000);
    const int n = l.decode(d.state, p + 8, int32_t(size), reinterpret_cast<int16_t *>(to->addr), int(room), 0);
    if (n < 0) {
        LOG("[opus] a packet of %u bytes, room for %llu samples: error %d\n", size, (unsigned long long)room, n);
        resp->result = kBadPacket;
        return;
    }
    uint32_t now = 0;
    l.control(d.state, kFinalRange, &now);
    if (range && now != range && d.different++ < 3) LOG("[opus] packet %u was decoded differently: %08x instead of %08x\n", d.packets, now, range);
    if (!d.packets++) LOG("[opus] the first packet: %u bytes, %d samples%s\n", size, n, range ? now == range ? ", decoded as it was made" : "" : ", nothing to compare with");
    out(resp, 0, size + 8), out(resp, 4, n);
    if (timed) out(resp, 8, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - since).count()));
}

void decoder(Service *s, IpcReq *req, IpcResp *resp) {
    auto &d = *static_cast<Decoder *>(s->state);
    switch (req->cmd) {  // (odd or even: with several streams or one; the decoder is the same)
    case 0: case 2: decode(d, req, resp, false, false); break;
    case 4: case 5: decode(d, req, resp, false, true); break;
    case 6: case 7: case 8: case 9: decode(d, req, resp, in<uint8_t>(req, 0) & 1, true); break;
    default: FATAL("IHardwareOpusDecoder command %u, which the runtime does not have yet\n", req->cmd);
    }
}

void open(const Parameters &p, IpcResp *resp) {
    if ((resp->result = p.wrong())) return;
    int bad = 0;
    void *state = library().create(p.rate, p.channels, p.streams, p.coupled, p.mapping, &bad);
    if (!state) { LOG("[opus] no decoder: error %d\n", bad), resp->result = kInvalidStreams; return; }
    LOG("[opus] a decoder: %d Hz, %d channels in %d streams, %d of them with two\n", p.rate, p.channels, p.streams, p.coupled);
    Service *s = service_new("IHardwareOpusDecoder", decoder, new Decoder{state, p});
    s->on_close = [](Service *s) {
        auto *d = static_cast<Decoder *>(s->state);
        LOG("[opus] a decoder closed after %u packets, %u of them decoded differently\n", d->packets, d->different);
        library().destroy(d->state);
        delete d;
    };
    ipc_return_object(resp, s);
}
void work_size(const Parameters &p, IpcResp *resp) {  // The game gives that much memory, which is not needed here
    if (!(resp->result = p.wrong())) out(resp, 0, uint32_t((library().size(p.streams, p.coupled) + p.rate * 120 / 1000 * p.channels * 2 + 0xFFF) & ~0xFFF));
}
}  // namespace

SERVICE("hwopus", hwopus) {
    switch (req->cmd) {
    case 0: case 4: open(one_stream(req), resp); break;
    case 1: case 5: case 8: work_size(one_stream(req), resp); break;
    case 2: case 6: open(many_streams(req, req->cmd == 6), resp); break;
    case 3: case 7: case 9: work_size(many_streams(req, req->cmd != 3), resp); break;
    default: FATAL("hwopus command %u, which the runtime does not have yet\n", req->cmd);
    }
}
