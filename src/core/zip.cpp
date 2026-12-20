// ZIP analysis and repair
//  - validates every entry (CRC-32, DEFLATE stream) without extracting anything to disk
//  - rebuilds a lost/damaged central directory from the local file headers
//  - salvages the readable part of a truncated last entry
//  - supports ZIP64 and data descriptors
#include "binio.h"
#include "inflate.h"
#include "repair.h"
#include <algorithm>
#include <cstring>

namespace trs {
namespace {

constexpr uint32_t SIG_LFH = 0x04034b50, SIG_CDH = 0x02014b50, SIG_EOCD = 0x06054b50,
                   SIG_Z64EOCD = 0x06064b50, SIG_Z64LOC = 0x07064b50, SIG_DD = 0x08074b50;

struct Entry {
    uint64_t lho = 0, entryEnd = 0, dataOff = 0, csize = 0, usize = 0;
    uint32_t crc = 0;
    uint16_t method = 0, flags = 0, time = 0, date = 0, verMade = 20, verNeed = 20, intAttr = 0;
    uint32_t extAttr = 0;
    std::string name;
    std::vector<uint8_t> extra, comment;
    bool truncated = false, damaged = false, salvaged = false, zip64Local = false;
    bool encrypted() const { return flags & 1; }
    bool isDir() const { return !name.empty() && name.back() == '/'; }
};

class FileSource : public ByteSource {
public:
    FileSource(InFile& f, uint64_t off, uint64_t limit, const Context& ctx) : f_(f), pos_(off), end_(limit), ctx_(ctx) {}
    int next() override {
        if (idx_ >= len_) {
            if (pos_ >= end_) return -1;
            size_t want = (size_t)std::min<uint64_t>(sizeof buf_, end_ - pos_);
            len_ = f_.readAt(pos_, buf_, want);
            pos_ += len_;
            idx_ = 0;
            if (!len_) return -1;
        }
        return buf_[idx_++];
    }
private:
    InFile& f_;
    uint64_t pos_, end_;
    const Context& ctx_;
    uint8_t buf_[65536];
    size_t len_ = 0, idx_ = 0;
};

// reads the zip64 extra field values in the order defined by the specification
void parseZip64Extra(const std::vector<uint8_t>& extra, uint64_t* usize, uint64_t* csize, uint64_t* lho,
                     bool needU, bool needC, bool needL) {
    size_t p = 0;
    while (p + 4 <= extra.size()) {
        uint16_t id = rd16le(&extra[p]), sz = rd16le(&extra[p + 2]);
        if (p + 4 + sz > extra.size()) break;
        if (id == 1) {
            size_t q = p + 4, e = p + 4 + sz;
            if (needU && q + 8 <= e) { *usize = rd64le(&extra[q]); q += 8; }
            if (needC && q + 8 <= e) { *csize = rd64le(&extra[q]); q += 8; }
            if (needL && q + 8 <= e) { *lho = rd64le(&extra[q]); q += 8; }
            return;
        }
        p += 4 + sz;
    }
}
bool hasZip64Extra(const std::vector<uint8_t>& extra) {
    size_t p = 0;
    while (p + 4 <= extra.size()) {
        uint16_t id = rd16le(&extra[p]), sz = rd16le(&extra[p + 2]);
        if (id == 1) return true;
        p += 4 + sz;
    }
    return false;
}
std::vector<uint8_t> stripZip64(const std::vector<uint8_t>& extra) {
    std::vector<uint8_t> out;
    size_t p = 0;
    while (p + 4 <= extra.size()) {
        uint16_t id = rd16le(&extra[p]), sz = rd16le(&extra[p + 2]);
        if (p + 4 + sz > extra.size()) break;
        if (id != 1) out.insert(out.end(), extra.begin() + p, extra.begin() + p + 4 + sz);
        p += 4 + sz;
    }
    return out;
}

// Parses a local file header. `unknownSizes` is set when a data descriptor defines the real sizes.
bool parseLfh(InFile& f, uint64_t off, Entry& e, bool& unknownSizes) {
    uint8_t h[30];
    if (f.readAt(off, h, 30) != 30 || rd32le(h) != SIG_LFH) return false;
    e = Entry();
    e.lho = off;
    e.verNeed = rd16le(h + 4);
    e.flags = rd16le(h + 6);
    e.method = rd16le(h + 8);
    e.time = rd16le(h + 10);
    e.date = rd16le(h + 12);
    e.crc = rd32le(h + 14);
    uint32_t cs = rd32le(h + 18), us = rd32le(h + 22);
    uint16_t nl = rd16le(h + 26), el = rd16le(h + 28);
    if (nl == 0 || off + 30 + nl + el > f.size()) return false;
    e.name.resize(nl);
    f.readAt(off + 30, &e.name[0], nl);
    e.extra.resize(el);
    if (el) f.readAt(off + 30 + nl, e.extra.data(), el);
    e.dataOff = off + 30 + nl + el;
    e.csize = cs; e.usize = us;
    e.zip64Local = hasZip64Extra(e.extra);
    if (cs == 0xFFFFFFFFu || us == 0xFFFFFFFFu) {
        uint64_t u = us, c = cs, l = 0;
        parseZip64Extra(e.extra, &u, &c, &l, us == 0xFFFFFFFFu, cs == 0xFFFFFFFFu, false);
        e.usize = u; e.csize = c;
    }
    unknownSizes = (e.flags & 8) && cs == 0 && us == 0 && e.crc == 0;
    if ((e.flags & 8) && !unknownSizes && e.method == 0 && e.csize == 0 && e.usize == 0) unknownSizes = true;
    return true;
}

// Locates the data descriptor right after the data and fills crc / sizes from it. Returns its length.
uint64_t readDescriptor(InFile& f, Entry& e, uint64_t dataEnd) {
    uint8_t d[28];
    size_t n = f.readAt(dataEnd, d, sizeof d);
    bool sig = n >= 4 && rd32le(d) == SIG_DD;
    size_t o = sig ? 4 : 0;
    // try 32-bit sizes, then 64-bit sizes
    if (n >= o + 12) {
        uint32_t c = rd32le(d + o), cs = rd32le(d + o + 4), us = rd32le(d + o + 8);
        if (cs == e.csize || (e.csize == 0 && sig)) {
            if (!(e.zip64Local && n >= o + 20 && rd64le(d + o + 4) == e.csize)) {
                e.crc = c; e.usize = us; if (!e.csize) e.csize = cs;
                return o + 12;
            }
        }
    }
    if (n >= o + 20) {
        uint32_t c = rd32le(d + o);
        uint64_t cs = rd64le(d + o + 4), us = rd64le(d + o + 12);
        if (cs == e.csize) { e.crc = c; e.usize = us; return o + 20; }
    }
    return 0;
}

// For entries whose compressed size is unknown (data descriptor): finds the descriptor signature.
bool findDescriptorEnd(InFile& f, Entry& e, uint64_t* dataEnd) {
    const size_t blk = 1 << 20;
    std::vector<uint8_t> b(blk + 32);
    uint64_t pos = e.dataOff;
    while (pos + 16 <= f.size()) {
        size_t got = f.readAt(pos, b.data(), b.size());
        if (got < 16) break;
        for (size_t i = 0; i + 16 <= got && i < blk; i++) {
            if (b[i] != 'P' || b[i + 1] != 'K' || b[i + 2] != 7 || b[i + 3] != 8) continue;
            uint64_t q = pos + i;
            uint64_t cs = q - e.dataOff;
            if (rd32le(&b[i + 8]) == (uint32_t)cs) { *dataEnd = q; return true; }
            if (i + 24 <= got && rd64le(&b[i + 8]) == cs) { *dataEnd = q; return true; }
        }
        if (got <= blk) break;
        pos += blk;
    }
    return false;
}

struct Verify { bool done = false; bool ok = true; };

// Checks data integrity of one entry (no extraction to disk).
Verify verifyEntry(InFile& f, const Entry& e, const Context& ctx) {
    Verify v;
    if (e.encrypted()) return v;
    if (e.method == 0) {
        uint32_t crc = 0;
        std::vector<uint8_t> buf(1 << 20);
        uint64_t done = 0;
        while (done < e.csize) {
            if (ctx.cancelled()) return v;
            size_t want = (size_t)std::min<uint64_t>(buf.size(), e.csize - done);
            if (f.readAt(e.dataOff + done, buf.data(), want) != want) { v.done = true; v.ok = false; return v; }
            crc = Crc32Update(crc, buf.data(), want);
            done += want;
        }
        v.done = true;
        v.ok = (crc == e.crc) && (e.csize == e.usize);
        return v;
    }
    if (e.method == 8) {
        FileSource src(f, e.dataOff, e.dataOff + e.csize, ctx);
        InflateResult r = Inflate(src, nullptr);
        v.done = true;
        v.ok = r.ok && r.crc == e.crc && r.outBytes == e.usize;
        return v;
    }
    return v;  // unsupported method: cannot verify
}

// ---- central directory ----
struct CdResult {
    bool found = false, valid = false;
    std::vector<Entry> entries;
    uint64_t eocdPos = 0;
};

bool findEocd(InFile& f, uint64_t* pos, uint8_t eocd[22]) {
    uint64_t fsz = f.size();
    if (fsz < 22) return false;
    uint64_t span = std::min<uint64_t>(fsz, 65557);
    std::vector<uint8_t> b((size_t)span);
    uint64_t start = fsz - span;
    f.readAt(start, b.data(), b.size());
    for (size_t i = b.size() - 22 + 1; i-- > 0;) {
        if (rd32le(&b[i]) != SIG_EOCD) continue;
        uint16_t cl = rd16le(&b[i + 20]);
        if (start + i + 22 + cl > fsz) continue;
        *pos = start + i;
        std::memcpy(eocd, &b[i], 22);
        return true;
    }
    return false;
}

uint64_t descriptorLen(InFile& f, const Entry& e) {
    if (!(e.flags & 8)) return 0;
    Entry t = e;
    uint64_t n = readDescriptor(f, t, e.dataOff + e.csize);
    return n;
}

CdResult readCentralDirectory(InFile& f) {
    CdResult r;
    uint8_t eo[22];
    uint64_t ep;
    if (!findEocd(f, &ep, eo)) return r;
    r.found = true;
    r.eocdPos = ep;
    uint64_t total = rd16le(eo + 10), cdSize = rd32le(eo + 12), cdOff = rd32le(eo + 16);
    if (total == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu) {
        uint8_t loc[20];
        if (ep >= 20 && f.readAt(ep - 20, loc, 20) == 20 && rd32le(loc) == SIG_Z64LOC) {
            uint64_t zoff = rd64le(loc + 8);
            uint8_t z[56];
            if (f.readAt(zoff, z, 56) == 56 && rd32le(z) == SIG_Z64EOCD) {
                total = rd64le(z + 32); cdSize = rd64le(z + 40); cdOff = rd64le(z + 48);
            } else return r;
        } else return r;
    }
    // some archives have data before the first entry (SFX stubs): locate the CD relative to the EOCD
    uint64_t prefix = 0;
    uint8_t sig[4];
    if (!(f.readAt(cdOff, sig, 4) == 4 && rd32le(sig) == SIG_CDH)) {
        if (ep >= cdSize && f.readAt(ep - cdSize, sig, 4) == 4 && rd32le(sig) == SIG_CDH) prefix = ep - cdSize - cdOff;
        else return r;
    }
    uint64_t p = cdOff + prefix;
    for (uint64_t i = 0; i < total; i++) {
        uint8_t h[46];
        if (f.readAt(p, h, 46) != 46 || rd32le(h) != SIG_CDH) return r;
        Entry e;
        e.verMade = rd16le(h + 4); e.verNeed = rd16le(h + 6); e.flags = rd16le(h + 8); e.method = rd16le(h + 10);
        e.time = rd16le(h + 12); e.date = rd16le(h + 14); e.crc = rd32le(h + 16);
        uint32_t cs = rd32le(h + 20), us = rd32le(h + 24);
        uint16_t nl = rd16le(h + 28), el = rd16le(h + 30), cl = rd16le(h + 32);
        e.intAttr = rd16le(h + 36); e.extAttr = rd32le(h + 38);
        uint32_t lh = rd32le(h + 42);
        if (!nl || p + 46 + nl + el + cl > f.size()) return r;
        e.name.resize(nl);
        f.readAt(p + 46, &e.name[0], nl);
        e.extra.resize(el);
        if (el) f.readAt(p + 46 + nl, e.extra.data(), el);
        e.comment.resize(cl);
        if (cl) f.readAt(p + 46 + nl + el, e.comment.data(), cl);
        e.csize = cs; e.usize = us; e.lho = lh;
        if (cs == 0xFFFFFFFFu || us == 0xFFFFFFFFu || lh == 0xFFFFFFFFu) {
            uint64_t u = us, c = cs, l = lh;
            parseZip64Extra(e.extra, &u, &c, &l, us == 0xFFFFFFFFu, cs == 0xFFFFFFFFu, lh == 0xFFFFFFFFu);
            e.usize = u; e.csize = c; e.lho = l;
        }
        e.lho += prefix;
        // validate the local header
        Entry l;
        bool unk;
        if (!parseLfh(f, e.lho, l, unk) || l.name != e.name) return r;
        e.dataOff = l.dataOff;
        e.zip64Local = l.zip64Local;
        if (e.dataOff + e.csize > f.size()) return r;
        e.entryEnd = e.dataOff + e.csize + descriptorLen(f, e);
        r.entries.push_back(std::move(e));
        p += 46 + nl + el + cl;
    }
    r.valid = true;
    return r;
}

// ---- sequential scan of local headers (used when the central directory is unusable) ----
struct ScanOut {
    std::vector<Entry> entries;
    uint64_t garbage = 0;
};

bool plausibleLfh(InFile& f, uint64_t off) {
    uint8_t h[30];
    if (f.readAt(off, h, 30) != 30 || rd32le(h) != SIG_LFH) return false;
    uint16_t nl = rd16le(h + 26);
    uint16_t ver = rd16le(h + 4);
    uint16_t method = rd16le(h + 8);
    if (!nl || ver > 100) return false;
    if (!(method == 0 || method == 8 || method == 9 || method == 12 || method == 14 || method == 93 || method == 95 || method == 98 || method == 99 || method == 1 || method == 6)) return false;
    return off + 30 + nl <= f.size();
}

bool findNextLfh(InFile& f, uint64_t from, uint64_t* found) {
    const size_t blk = 1 << 20;
    std::vector<uint8_t> b(blk + 32);
    uint64_t pos = from;
    while (pos + 30 <= f.size()) {
        size_t got = f.readAt(pos, b.data(), b.size());
        if (got < 30) break;
        for (size_t i = 0; i + 4 <= got && i < blk; i++) {
            if (b[i] == 'P' && b[i + 1] == 'K' && b[i + 2] == 3 && b[i + 3] == 4 && plausibleLfh(f, pos + i)) { *found = pos + i; return true; }
        }
        if (got <= blk) break;
        pos += blk;
    }
    return false;
}

ScanOut scanLocal(InFile& f, const Context& ctx) {
    ScanOut s;
    uint64_t fsz = f.size();
    uint64_t pos = 0;
    if (!findNextLfh(f, 0, &pos)) return s;
    while (pos + 30 <= fsz) {
        if (ctx.cancelled()) break;
        ctx.report(0.5 * (double)pos / (double)fsz);
        uint8_t sg[4];
        f.readAt(pos, sg, 4);
        uint32_t sig = rd32le(sg);
        if (sig == SIG_CDH || sig == SIG_EOCD || sig == SIG_Z64EOCD) break;
        Entry e;
        bool unk = false;
        if (sig != SIG_LFH || !parseLfh(f, pos, e, unk)) {
            uint64_t nx;
            if (findNextLfh(f, pos + 1, &nx)) { s.garbage += nx - pos; pos = nx; continue; }
            // possibly a central directory further on: stop
            break;
        }
        uint64_t dataEnd = 0;
        if (unk) {
            bool resolved = false;
            if (e.method == 8) {
                FileSource src(f, e.dataOff, fsz, ctx);
                InflateResult ir = Inflate(src, nullptr);
                if (ir.ok) {
                    e.csize = ir.consumed; e.usize = ir.outBytes; e.crc = ir.crc;
                    dataEnd = e.dataOff + e.csize;
                    resolved = true;
                    Entry t = e;
                    uint64_t dl = readDescriptor(f, t, dataEnd);
                    if (dl) { e.entryEnd = dataEnd + dl; if (t.crc != ir.crc) e.damaged = true; e.crc = t.crc; }
                    else e.entryEnd = dataEnd;
                } else if (ir.inputEnded) {
                    e.truncated = true;
                    e.csize = fsz - e.dataOff;
                    e.entryEnd = fsz;
                    s.entries.push_back(std::move(e));
                    break;
                }
            }
            if (!resolved) {
                if (findDescriptorEnd(f, e, &dataEnd)) {
                    e.csize = dataEnd - e.dataOff;
                    uint64_t dl = readDescriptor(f, e, dataEnd);
                    e.entryEnd = dataEnd + dl;
                } else {
                    e.truncated = true;
                    e.csize = fsz - e.dataOff;
                    e.entryEnd = fsz;
                    s.entries.push_back(std::move(e));
                    break;
                }
            }
        } else {
            if (e.dataOff + e.csize > fsz) {
                e.truncated = true;
                e.csize = fsz - e.dataOff;
                e.entryEnd = fsz;
                s.entries.push_back(std::move(e));
                break;
            }
            dataEnd = e.dataOff + e.csize;
            uint64_t dl = (e.flags & 8) ? readDescriptor(f, e, dataEnd) : 0;
            e.entryEnd = dataEnd + dl;
        }
        if (e.isDir()) e.extAttr = 0x10;
        s.entries.push_back(std::move(e));
        pos = s.entries.back().entryEnd;
    }
    return s;
}

// ---- writing ----
void buildCdEntry(std::vector<uint8_t>& cd, const Entry& e, uint64_t newLho) {
    bool z64u = e.usize >= 0xFFFFFFFFull, z64c = e.csize >= 0xFFFFFFFFull, z64l = newLho >= 0xFFFFFFFFull;
    std::vector<uint8_t> extra = stripZip64(e.extra);
    if (z64u || z64c || z64l) {
        std::vector<uint8_t> z;
        if (z64u) wr64le(z, e.usize);
        if (z64c) wr64le(z, e.csize);
        if (z64l) wr64le(z, newLho);
        std::vector<uint8_t> ex;
        wr16le(ex, 1); wr16le(ex, (uint16_t)z.size());
        ex.insert(ex.end(), z.begin(), z.end());
        extra.insert(extra.begin(), ex.begin(), ex.end());
    }
    uint16_t need = (z64u || z64c || z64l) ? std::max<uint16_t>(e.verNeed, 45) : e.verNeed;
    wr32le(cd, SIG_CDH);
    wr16le(cd, e.verMade);
    wr16le(cd, need);
    wr16le(cd, e.flags);
    wr16le(cd, e.method);
    wr16le(cd, e.time);
    wr16le(cd, e.date);
    wr32le(cd, e.crc);
    wr32le(cd, z64c ? 0xFFFFFFFFu : (uint32_t)e.csize);
    wr32le(cd, z64u ? 0xFFFFFFFFu : (uint32_t)e.usize);
    wr16le(cd, (uint16_t)e.name.size());
    wr16le(cd, (uint16_t)extra.size());
    wr16le(cd, (uint16_t)e.comment.size());
    wr16le(cd, 0);
    wr16le(cd, e.intAttr);
    wr32le(cd, e.extAttr);
    wr32le(cd, z64l ? 0xFFFFFFFFu : (uint32_t)newLho);
    cd.insert(cd.end(), e.name.begin(), e.name.end());
    cd.insert(cd.end(), extra.begin(), extra.end());
    cd.insert(cd.end(), e.comment.begin(), e.comment.end());
}

}  // namespace

Report ZipProcess(const fs::path& in, const fs::path* outPath, const RepairOptions& opt, const Context& ctx) {
    Report r;
    r.kind = FileKind::ZIP;
    InFile f;
    if (!f.open(in)) { r.status = RepairStatus::Failed; r.error("common.cannot_open"); return r; }
    r.inputSize = f.size();
    if (f.size() < 22) { r.status = RepairStatus::Failed; r.error("zip.too_small"); return r; }

    CdResult cd = readCentralDirectory(f);
    std::vector<Entry> entries;
    uint64_t garbage = 0;
    bool structureOk = cd.valid;
    if (structureOk) {
        entries = std::move(cd.entries);
        r.info("zip.cd_ok", {ToStr(entries.size())});
    } else {
        if (!cd.found) r.warn("zip.eocd_missing");
        else r.warn("zip.cd_invalid");
        ScanOut s = scanLocal(f, ctx);
        if (ctx.cancelled()) { r.status = RepairStatus::Failed; r.error("common.cancelled"); return r; }
        entries = std::move(s.entries);
        garbage = s.garbage;
        if (entries.empty()) { r.status = RepairStatus::Failed; r.error("zip.no_entries"); return r; }
        r.info("zip.entries_recovered", {ToStr(entries.size())});
        if (garbage) r.warn("zip.garbage", {ToStr(garbage)});
    }

    // verify data of all entries
    uint64_t verifiedBytes = 0, totalBytes = 0;
    for (auto& e : entries) totalBytes += e.csize;
    size_t damagedCount = 0, unverified = 0, truncCount = 0;
    for (auto& e : entries) {
        if (ctx.cancelled()) { r.status = RepairStatus::Failed; r.error("common.cancelled"); return r; }
        if (e.truncated) { truncCount++; r.warn("zip.entry_truncated", {e.name}); continue; }
        Verify v = verifyEntry(f, e, ctx);
        if (!v.done) unverified++;
        else if (!v.ok || e.damaged) {
            e.damaged = true;
            damagedCount++;
            if (damagedCount <= 25) r.warn("zip.entry_damaged", {e.name});
        }
        verifiedBytes += e.csize;
        ctx.report((structureOk ? 0.0 : 0.5) + (structureOk ? 1.0 : 0.5) * (totalBytes ? (double)verifiedBytes / (double)totalBytes : 1.0) * 0.9);
    }
    if (damagedCount > 25) r.warn("zip.more_damaged", {ToStr(damagedCount - 25)});
    if (unverified) r.info("zip.unverified", {ToStr(unverified)});

    if (structureOk && !damagedCount) {
        r.status = RepairStatus::Healthy;
        r.info("zip.healthy", {ToStr(entries.size())});
        ctx.report(1.0);
        return r;
    }
    if (structureOk && damagedCount && !(outPath && opt.dropDamagedZipEntries)) {
        r.status = RepairStatus::Damaged;
        r.warn("zip.damaged_entries", {ToStr(damagedCount)});
        r.info("zip.nothing_to_rebuild");
        return r;
    }
    if (!outPath) { r.status = RepairStatus::NeedsRepair; r.info("zip.needs_repair"); return r; }

    // ---- rebuild ----
    OutFile o;
    if (!o.open(*outPath)) { r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    std::vector<uint8_t> cdBytes;
    uint64_t count = 0, dropped = 0, salvagedCount = 0;
    uint64_t totalCopy = 0;
    for (auto& e : entries) totalCopy += e.entryEnd - e.lho;
    o.setExpected(totalCopy);
    auto fail = [&](const char* id) {
        o.close();
        r.status = RepairStatus::Failed;
        r.error(ctx.cancelled() ? "common.cancelled" : id, {PathToUtf8(*outPath)});
    };
    for (auto& e : entries) {
        if (ctx.cancelled()) { fail("common.cannot_write"); return r; }
        if (e.truncated) {
            bool canSalvage = opt.keepPartialZipEntries && !e.encrypted() && (e.method == 0 || e.method == 8) && !e.isDir();
            uint64_t outBytes = 0;
            uint32_t crc = 0;
            if (canSalvage) {
                if (e.method == 0) {
                    outBytes = e.csize;
                    std::vector<uint8_t> buf(1 << 20);
                    uint64_t done = 0;
                    while (done < outBytes) {
                        size_t want = (size_t)std::min<uint64_t>(buf.size(), outBytes - done);
                        if (f.readAt(e.dataOff + done, buf.data(), want) != want) { outBytes = done; break; }
                        crc = Crc32Update(crc, buf.data(), want);
                        done += want;
                    }
                } else {
                    FileSource src(f, e.dataOff, f.size(), ctx);
                    InflateResult ir = Inflate(src, nullptr);
                    outBytes = ir.outBytes;
                    crc = ir.crc;
                }
            }
            if (!canSalvage || outBytes == 0 || outBytes >= 0xFFFFFFFFull) {
                dropped++;
                r.warn("zip.entry_dropped", {e.name});
                continue;
            }
            Entry s = e;
            s.method = 0; s.flags = (uint16_t)(e.flags & 0x0800); s.crc = crc;
            s.csize = s.usize = outBytes; s.extra.clear(); s.verNeed = 20;
            uint64_t newLho = o.pos();
            std::vector<uint8_t> h;
            wr32le(h, SIG_LFH); wr16le(h, 20); wr16le(h, s.flags); wr16le(h, 0); wr16le(h, s.time); wr16le(h, s.date);
            wr32le(h, crc); wr32le(h, (uint32_t)outBytes); wr32le(h, (uint32_t)outBytes);
            wr16le(h, (uint16_t)s.name.size()); wr16le(h, 0);
            h.insert(h.end(), s.name.begin(), s.name.end());
            o.write(h);
            if (e.method == 0) {
                if (!o.copyFrom(f, e.dataOff, outBytes, ctx)) { fail("common.cannot_write"); return r; }
            } else {
                FileSource src(f, e.dataOff, f.size(), ctx);
                Inflate(src, [&](const uint8_t* p, size_t n) { o.write(p, n); });
            }
            if (!o.ok()) { fail("common.cannot_write"); return r; }
            buildCdEntry(cdBytes, s, newLho);
            count++; salvagedCount++;
            r.warn("zip.partial_salvaged", {e.name, ToStr(outBytes)});
            continue;
        }
        if (e.damaged && opt.dropDamagedZipEntries) {
            dropped++;
            r.warn("zip.entry_dropped", {e.name});
            continue;
        }
        uint64_t newLho = o.pos();
        if (!o.copyFrom(f, e.lho, e.entryEnd - e.lho, ctx)) { fail("common.cannot_write"); return r; }
        buildCdEntry(cdBytes, e, newLho);
        count++;
    }
    if (!count) { fail("zip.no_entries"); return r; }
    uint64_t cdOff = o.pos(), cdSize = cdBytes.size();
    o.write(cdBytes);
    bool z64 = count >= 0xFFFF || cdOff >= 0xFFFFFFFFull || cdSize >= 0xFFFFFFFFull;
    std::vector<uint8_t> tail;
    if (z64) {
        uint64_t z64Off = o.pos() + 0;  // zip64 EOCD directly follows the central directory
        wr32le(tail, SIG_Z64EOCD); wr64le(tail, 44); wr16le(tail, 45); wr16le(tail, 45);
        wr32le(tail, 0); wr32le(tail, 0); wr64le(tail, count); wr64le(tail, count); wr64le(tail, cdSize); wr64le(tail, cdOff);
        wr32le(tail, SIG_Z64LOC); wr32le(tail, 0); wr64le(tail, z64Off); wr32le(tail, 1);
    }
    wr32le(tail, SIG_EOCD); wr16le(tail, 0); wr16le(tail, 0);
    wr16le(tail, z64 ? 0xFFFF : (uint16_t)count); wr16le(tail, z64 ? 0xFFFF : (uint16_t)count);
    wr32le(tail, z64 ? 0xFFFFFFFFu : (uint32_t)cdSize); wr32le(tail, z64 ? 0xFFFFFFFFu : (uint32_t)cdOff);
    wr16le(tail, 0);
    o.write(tail);
    if (!o.close()) { fail("common.cannot_write"); return r; }
    bool lossy = dropped || salvagedCount || damagedCount || truncCount;
    r.status = lossy ? RepairStatus::Partial : RepairStatus::Repaired;
    r.info("zip.repair_done", {ToStr(count)});
    ctx.report(1.0);
    return r;
}

}  // namespace trs
