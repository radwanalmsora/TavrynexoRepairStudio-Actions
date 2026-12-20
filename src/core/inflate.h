// Small streaming DEFLATE decoder (RFC 1951), used to verify and salvage ZIP entries.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>

namespace trs {

class ByteSource {
public:
    virtual ~ByteSource() {}
    virtual int next() = 0;  // next byte, or -1 at end of input
};

struct InflateResult {
    bool ok = false;           // a complete, valid stream was decoded
    bool inputEnded = false;   // failed because the input ran out
    uint64_t consumed = 0;     // input bytes consumed
    uint64_t outBytes = 0;     // bytes produced (also valid on failure: the decodable prefix)
    uint32_t crc = 0;          // CRC-32 of the produced bytes
};

using InflateSink = std::function<void(const uint8_t*, size_t)>;
InflateResult Inflate(ByteSource& src, const InflateSink& sink);

}  // namespace trs
