// Reading a request to a service, and writing its answer.
#pragma once
#include <cstdint>
#include <cstring>

#include "../core/core.hpp"

extern "C" {
#include "ipc.h"
}

template <class T> T in(const IpcReq *r, uint32_t at) {
    T v{};
    if (at + sizeof v <= r->data_size) std::memcpy(&v, r->data + at, sizeof v);
    return v;
}
template <class T> void out(IpcResp *r, uint32_t at, T v) {
    std::memcpy(r->data + at, &v, sizeof v);
    resp_size(r, at + sizeof v);
}
inline uint8_t *host(const IpcBuf *b) { return reinterpret_cast<uint8_t *>(b->addr); }
