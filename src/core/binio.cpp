#include "binio.h"
#include <algorithm>
#include <cstring>

namespace trs {

std::string HumanSize(uint64_t b) {
    const char* u[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)b;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    char buf[64];
    if (i == 0) snprintf(buf, sizeof buf, "%llu B", (unsigned long long)b);
    else snprintf(buf, sizeof buf, "%.2f %s", v, u[i]);
    return buf;
}

std::string PathToUtf8(const fs::path& p) { return p.u8string(); }
fs::path PathFromUtf8(const std::string& s) { return fs::u8path(s); }

bool InFile::open(const fs::path& p) {
    f_.open(p, std::ios::binary | std::ios::in);
    if (!f_) return false;
    f_.seekg(0, std::ios::end);
    std::streamoff e = f_.tellg();
    if (e < 0) return false;
    size_ = (uint64_t)e;
    f_.seekg(0, std::ios::beg);
    cache_.assign(1 << 20, 0);
    cacheLen_ = 0;
    return true;
}

bool InFile::fill(uint64_t off) {
    if (off >= size_) { cacheLen_ = 0; return false; }
    f_.clear();
    f_.seekg((std::streamoff)off, std::ios::beg);
    f_.read((char*)cache_.data(), (std::streamsize)cache_.size());
    std::streamsize got = f_.gcount();
    f_.clear();
    cacheOff_ = off;
    cacheLen_ = (size_t)(got < 0 ? 0 : got);
    return cacheLen_ > 0;
}

size_t InFile::readAt(uint64_t off, void* buf, size_t n) {
    uint8_t* out = (uint8_t*)buf;
    size_t done = 0;
    while (done < n) {
        uint64_t cur = off + done;
        if (cur >= size_) break;
        if (!(cacheLen_ && cur >= cacheOff_ && cur < cacheOff_ + cacheLen_)) {
            // Big reads bypass the cache
            if (n - done >= cache_.size()) {
                f_.clear();
                f_.seekg((std::streamoff)cur, std::ios::beg);
                f_.read((char*)out + done, (std::streamsize)(n - done));
                std::streamsize got = f_.gcount();
                f_.clear();
                if (got <= 0) break;
                done += (size_t)got;
                continue;
            }
            if (!fill(cur)) break;
        }
        size_t inCache = (size_t)(cacheOff_ + cacheLen_ - cur);
        size_t take = std::min(inCache, n - done);
        std::memcpy(out + done, cache_.data() + (cur - cacheOff_), take);
        done += take;
    }
    return done;
}

bool OutFile::open(const fs::path& p) {
    f_.open(p, std::ios::binary | std::ios::out | std::ios::trunc);
    ok_ = (bool)f_;
    pos_ = 0;
    return ok_;
}

bool OutFile::write(const void* data, size_t n) {
    if (!ok_) return false;
    if (n) {
        f_.write((const char*)data, (std::streamsize)n);
        if (!f_) { ok_ = false; return false; }
        pos_ += n;
    }
    return true;
}

bool OutFile::copyFrom(InFile& in, uint64_t off, uint64_t len, const Context& ctx) {
    std::vector<uint8_t> buf(1 << 20);
    uint64_t done = 0;
    while (done < len) {
        if (ctx.cancelled()) { ok_ = false; return false; }
        size_t want = (size_t)std::min<uint64_t>(buf.size(), len - done);
        size_t got = in.readAt(off + done, buf.data(), want);
        if (got != want) { ok_ = false; return false; }
        if (!write(buf.data(), got)) return false;
        done += got;
        if (expected_) ctx.report((double)pos_ / (double)expected_);
    }
    return true;
}

bool OutFile::close() {
    if (f_.is_open()) {
        f_.flush();
        if (!f_) ok_ = false;
        f_.close();
    }
    return ok_;
}

static uint32_t g_crcTable[256];
static bool g_crcInit = false;
uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t n) {
    if (!g_crcInit) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            g_crcTable[i] = c;
        }
        g_crcInit = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; i++) crc = g_crcTable[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
}  // namespace trs
