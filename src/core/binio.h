// Buffered binary file helpers (64-bit safe)
#pragma once
#include "common.h"
#include <fstream>

namespace trs {

inline uint16_t rd16le(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t rd32le(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
inline uint64_t rd64le(const uint8_t* p) { return (uint64_t)rd32le(p) | ((uint64_t)rd32le(p + 4) << 32); }
inline uint32_t rd32be(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
inline uint64_t rd64be(const uint8_t* p) { return ((uint64_t)rd32be(p) << 32) | rd32be(p + 4); }
inline uint16_t rd16be(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }

inline void wr16le(std::vector<uint8_t>& v, uint16_t x) { v.push_back(x & 0xFF); v.push_back(x >> 8); }
inline void wr32le(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; i++) v.push_back((x >> (8 * i)) & 0xFF); }
inline void wr64le(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; i++) v.push_back((uint8_t)((x >> (8 * i)) & 0xFF)); }
inline void wr16be(std::vector<uint8_t>& v, uint16_t x) { v.push_back(x >> 8); v.push_back(x & 0xFF); }
inline void wr32be(std::vector<uint8_t>& v, uint32_t x) { for (int i = 3; i >= 0; i--) v.push_back((x >> (8 * i)) & 0xFF); }
inline void wr64be(std::vector<uint8_t>& v, uint64_t x) { for (int i = 7; i >= 0; i--) v.push_back((uint8_t)((x >> (8 * i)) & 0xFF)); }
inline void put32be(uint8_t* p, uint32_t x) { p[0] = x >> 24; p[1] = x >> 16; p[2] = x >> 8; p[3] = x; }
inline void put64be(uint8_t* p, uint64_t x) { put32be(p, (uint32_t)(x >> 32)); put32be(p + 4, (uint32_t)x); }

class InFile {
public:
    bool open(const fs::path& p);
    uint64_t size() const { return size_; }
    // Reads up to n bytes at offset; returns the number of bytes actually read.
    size_t readAt(uint64_t off, void* buf, size_t n);
    // Reads exactly n bytes or returns false.
    bool readExact(uint64_t off, void* buf, size_t n) { return readAt(off, buf, n) == n; }
private:
    std::ifstream f_;
    uint64_t size_ = 0;
    std::vector<uint8_t> cache_;
    uint64_t cacheOff_ = 0;
    size_t cacheLen_ = 0;
    bool fill(uint64_t off);
};

class OutFile {
public:
    bool open(const fs::path& p);
    bool write(const void* data, size_t n);
    bool write(const std::vector<uint8_t>& v) { return write(v.data(), v.size()); }
    uint64_t pos() const { return pos_; }
    bool copyFrom(InFile& in, uint64_t off, uint64_t len, const Context& ctx);
    bool close();
    bool ok() const { return ok_; }
    void setExpected(uint64_t total) { expected_ = total; }  // enables progress reporting in copyFrom
private:
    uint64_t expected_ = 0;
    std::ofstream f_;
    uint64_t pos_ = 0;
    bool ok_ = true;
};

uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t n);  // crc starts at 0
}  // namespace trs
