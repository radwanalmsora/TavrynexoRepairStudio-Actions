// MP4 / MOV analysis and repair
//  - fixes wrong box sizes, drops trailing garbage / half-written boxes
//  - trims sample tables of a truncated file so the remaining media plays
//  - trims fragmented MP4 to the last complete fragment
//  - a missing/truncated 'moov' cannot be rebuilt without a reference file (reported honestly)
#include "binio.h"
#include "repair.h"
#include <algorithm>
#include <cstring>
#include <map>

namespace trs {
namespace {

struct TopBox {
    uint64_t off = 0;
    uint64_t size = 0;       // actual size used for output (clamped to the file)
    uint32_t hdr = 8;        // header size in the source (8 or 16)
    char type[5] = {0};
    bool truncated = false;  // declared size runs past the end of the file
    bool extended = false;   // size was too small and was extended over following garbage
    bool is(const char* t) const { return std::memcmp(type, t, 4) == 0; }
};

bool isTypeChar(uint8_t c) { return c >= 0x20 && c <= 0x7E; }
bool isKnownTop(const char* t) {
    static const char* k[] = {"ftyp", "moov", "mdat", "free", "skip", "wide", "uuid", "moof", "mfra", "styp", "sidx", "pnot",
                              "junk", "meta", "pdin", "prft", "emsg", "ssix", "cmov", "PICT", "XMP_", "udta", "mfro", "tfra"};
    for (const char* x : k) if (std::memcmp(t, x, 4) == 0) return true;
    return false;
}

// Looks for a plausible top-level box start at or after `from`.
bool findNextBox(InFile& f, uint64_t from, uint64_t* found) {
    static const char* types[] = {"ftyp", "moov", "mdat", "moof", "free", "skip", "styp"};
    const size_t blk = 1 << 20;
    std::vector<uint8_t> b(blk + 32);
    uint64_t pos = from;
    while (pos + 8 <= f.size()) {
        size_t got = f.readAt(pos, b.data(), b.size());
        if (got < 8) return false;
        for (size_t i = 0; i + 8 <= got && i < blk; i++) {
            for (const char* t : types) {
                if (b[i + 4] != (uint8_t)t[0] || std::memcmp(&b[i + 4], t, 4) != 0) continue;
                uint64_t at = pos + i;
                uint32_t sz = rd32be(&b[i]);
                uint8_t child[8] = {0};
                bool ok = false;
                if (!std::strcmp(t, "moov")) {
                    f.readAt(at + 8, child, 8);
                    ok = sz >= 16 && at + sz <= f.size() && std::memcmp(child + 4, "mvhd", 4) == 0;
                } else if (!std::strcmp(t, "moof")) {
                    f.readAt(at + 8, child, 8);
                    ok = sz >= 16 && std::memcmp(child + 4, "mfhd", 4) == 0;
                } else if (!std::strcmp(t, "ftyp")) {
                    ok = sz >= 16 && sz <= 1024 && at + sz <= f.size();
                } else if (!std::strcmp(t, "mdat")) {
                    ok = sz == 0 || sz == 1 || sz >= 8;
                } else {
                    ok = sz >= 8 && at + sz <= f.size();
                }
                if (ok) { *found = at; return true; }
            }
        }
        if (got <= blk) break;
        pos += blk;
    }
    return false;
}

struct ScanResult {
    std::vector<TopBox> boxes;
    uint64_t garbage = 0;       // dropped bytes between/after boxes
    uint64_t tailJunk = 0;
    bool resynced = false;
};

ScanResult scanTop(InFile& f) {
    ScanResult s;
    uint64_t pos = 0, fsz = f.size();
    while (pos + 8 <= fsz) {
        uint8_t h[16] = {0};
        size_t got = f.readAt(pos, h, 16);
        uint32_t sz32 = rd32be(h);
        bool typeOk = isTypeChar(h[4]) && isTypeChar(h[5]) && isTypeChar(h[6]) && isTypeChar(h[7]);
        uint64_t size = 0;
        uint32_t hdr = 8;
        bool valid = typeOk;
        if (valid) {
            if (sz32 == 1) {
                if (got < 16) valid = false;
                else { size = rd64be(h + 8); hdr = 16; }
            } else if (sz32 == 0) size = fsz - pos;
            else size = sz32;
            if (valid && size < hdr) valid = false;
        }
        if (!valid) {
            uint64_t next = 0;
            s.resynced = true;
            bool found = findNextBox(f, pos + 1, &next);
            uint64_t end = found ? next : fsz;
            if (!s.boxes.empty() && s.boxes.back().is("mdat")) {
                // the mdat size field was too small: the "garbage" is really media data
                TopBox& m = s.boxes.back();
                m.size = end - m.off;
                m.extended = true;
            } else {
                s.garbage += end - pos;
            }
            pos = end;
            continue;
        }
        TopBox b;
        b.off = pos; b.hdr = hdr; b.size = size;
        std::memcpy(b.type, h + 4, 4);
        if (pos + size > fsz) { b.truncated = true; b.size = fsz - pos; }
        if (!isKnownTop(b.type) && b.truncated) {
            // an unknown box running past the end of the file is almost certainly trailing junk
            s.garbage += fsz - pos;
            s.resynced = true;
            pos = fsz;
            break;
        }
        s.boxes.push_back(b);
        pos += b.size;
        if (b.truncated) break;
    }
    if (pos < fsz) s.tailJunk = fsz - pos;
    return s;
}

// ---- in-memory box tree (only for moov) ----
struct Node {
    std::string type;
    std::vector<uint8_t> data;   // payload for leaf boxes
    std::vector<Node> kids;
    bool container = false;
};

bool isContainer(const std::string& t) {
    return t == "moov" || t == "trak" || t == "mdia" || t == "minf" || t == "stbl" || t == "edts";
}

bool parseBoxes(const uint8_t* p, size_t n, std::vector<Node>& out, int depth) {
    if (depth > 12) return false;
    size_t pos = 0;
    while (pos < n) {
        if (n - pos < 8) return false;
        uint64_t size = rd32be(p + pos);
        size_t hdr = 8;
        if (size == 1) { if (n - pos < 16) return false; size = rd64be(p + pos + 8); hdr = 16; }
        else if (size == 0) size = n - pos;
        if (size < hdr || size > n - pos) return false;
        Node nd;
        nd.type.assign((const char*)p + pos + 4, 4);
        const uint8_t* body = p + pos + hdr;
        size_t blen = (size_t)(size - hdr);
        if (isContainer(nd.type)) {
            nd.container = true;
            if (!parseBoxes(body, blen, nd.kids, depth + 1)) return false;
        } else nd.data.assign(body, body + blen);
        out.push_back(std::move(nd));
        pos += (size_t)size;
    }
    return true;
}

size_t sizeOf(const Node& n) {
    size_t s = 8;
    if (n.container) for (const Node& k : n.kids) s += sizeOf(k);
    else s += n.data.size();
    return s;
}
void serialize(const Node& n, std::vector<uint8_t>& out) {
    wr32be(out, (uint32_t)sizeOf(n));
    out.insert(out.end(), n.type.begin(), n.type.end());
    if (n.container) for (const Node& k : n.kids) serialize(k, out);
    else out.insert(out.end(), n.data.begin(), n.data.end());
}
Node* child(Node& n, const char* t) {
    for (Node& k : n.kids) if (k.type == t) return &k;
    return nullptr;
}

struct Track {
    Node* trak = nullptr;
    Node *stbl = nullptr, *stsz = nullptr, *stco = nullptr, *stsc = nullptr, *stts = nullptr, *ctts = nullptr,
         *stss = nullptr, *sdtp = nullptr, *mdhd = nullptr, *tkhd = nullptr, *elst = nullptr;
    bool co64 = false;
    uint32_t trackId = 0;
    uint32_t sampleSize = 0, sampleCount = 0;
    std::vector<uint32_t> sizes;
    std::vector<uint64_t> chunkOff;
    struct Sc { uint32_t first, spc, desc; };
    std::vector<Sc> stscE;
    std::vector<std::pair<uint32_t, uint32_t>> sttsE;
    uint32_t keep = 0, chunksUsed = 0, lastChunkCount = 0;
    bool valid = false;
    uint32_t sizeOfSample(uint32_t i) const { return sampleSize ? sampleSize : sizes[i]; }
};

bool parseTrack(Node& trak, Track& t) {
    t.trak = &trak;
    Node* mdia = child(trak, "mdia");
    if (!mdia) return false;
    Node* minf = child(*mdia, "minf");
    if (!minf) return false;
    t.stbl = child(*minf, "stbl");
    if (!t.stbl) return false;
    t.mdhd = child(*mdia, "mdhd");
    t.tkhd = child(trak, "tkhd");
    Node* edts = child(trak, "edts");
    if (edts) t.elst = child(*edts, "elst");
    t.stsz = child(*t.stbl, "stsz");
    t.stco = child(*t.stbl, "stco");
    t.co64 = false;
    if (!t.stco) { t.stco = child(*t.stbl, "co64"); t.co64 = t.stco != nullptr; }
    t.stsc = child(*t.stbl, "stsc");
    t.stts = child(*t.stbl, "stts");
    t.ctts = child(*t.stbl, "ctts");
    t.stss = child(*t.stbl, "stss");
    t.sdtp = child(*t.stbl, "sdtp");
    if (!t.stsz || !t.stco || !t.stsc || !t.stts || !t.mdhd || !t.tkhd) return false;
    if (t.tkhd->data.size() >= 16) {
        const uint8_t* d = t.tkhd->data.data();
        t.trackId = d[0] == 1 ? rd32be(d + 20) : rd32be(d + 12);
    }
    // stsz
    {
        const auto& d = t.stsz->data;
        if (d.size() < 12) return false;
        t.sampleSize = rd32be(d.data() + 4);
        t.sampleCount = rd32be(d.data() + 8);
        if (!t.sampleSize) {
            if (d.size() < 12 + (size_t)t.sampleCount * 4) return false;
            t.sizes.resize(t.sampleCount);
            for (uint32_t i = 0; i < t.sampleCount; i++) t.sizes[i] = rd32be(d.data() + 12 + (size_t)i * 4);
        }
    }
    // chunk offsets
    {
        const auto& d = t.stco->data;
        if (d.size() < 8) return false;
        uint32_t n = rd32be(d.data() + 4);
        size_t w = t.co64 ? 8 : 4;
        if (d.size() < 8 + (size_t)n * w) return false;
        t.chunkOff.resize(n);
        for (uint32_t i = 0; i < n; i++)
            t.chunkOff[i] = t.co64 ? rd64be(d.data() + 8 + (size_t)i * 8) : rd32be(d.data() + 8 + (size_t)i * 4);
    }
    // stsc
    {
        const auto& d = t.stsc->data;
        if (d.size() < 8) return false;
        uint32_t n = rd32be(d.data() + 4);
        if (d.size() < 8 + (size_t)n * 12) return false;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t* e = d.data() + 8 + (size_t)i * 12;
            t.stscE.push_back({rd32be(e), rd32be(e + 4), rd32be(e + 8)});
        }
        if (t.stscE.empty() || t.stscE[0].first != 1) return false;
        for (size_t i = 1; i < t.stscE.size(); i++)
            if (t.stscE[i].first <= t.stscE[i - 1].first) return false;
    }
    // stts
    {
        const auto& d = t.stts->data;
        if (d.size() < 8) return false;
        uint32_t n = rd32be(d.data() + 4);
        if (d.size() < 8 + (size_t)n * 8) return false;
        for (uint32_t i = 0; i < n; i++)
            t.sttsE.push_back({rd32be(d.data() + 8 + (size_t)i * 8), rd32be(d.data() + 12 + (size_t)i * 8)});
    }
    t.valid = true;
    return true;
}

struct Region { uint64_t start, end; };

bool available(const std::vector<Region>& regs, uint64_t off, uint64_t sz) {
    for (const Region& r : regs)
        if (off >= r.start && off + sz <= r.end) return true;
    return false;
}

void computeKeep(Track& t, const std::vector<Region>& regs) {
    uint64_t idx = 0;
    size_t sci = 0;
    bool stop = false;
    t.chunksUsed = 0; t.lastChunkCount = 0;
    for (size_t c = 0; c < t.chunkOff.size() && !stop && idx < t.sampleCount; c++) {
        while (sci + 1 < t.stscE.size() && t.stscE[sci + 1].first - 1 <= c) sci++;
        uint32_t spc = t.stscE[sci].spc;
        uint64_t off = t.chunkOff[c];
        uint32_t taken = 0;
        for (uint32_t k = 0; k < spc && idx < t.sampleCount; k++) {
            uint32_t sz = t.sizeOfSample((uint32_t)idx);
            if (!available(regs, off, sz)) { stop = true; break; }
            off += sz; idx++; taken++;
        }
        if (taken) { t.chunksUsed = (uint32_t)c + 1; t.lastChunkCount = taken; }
    }
    t.keep = (uint32_t)idx;
}

uint64_t mediaDuration(const Track& t, uint32_t n) {
    uint64_t dur = 0, left = n;
    for (auto& e : t.sttsE) {
        uint64_t c = std::min<uint64_t>(e.first, left);
        dur += c * e.second;
        left -= c;
        if (!left) break;
    }
    return dur;
}

void storeChunkOffsets(Track& t) {
    std::vector<uint8_t> d(t.stco->data.begin(), t.stco->data.begin() + 4);
    wr32be(d, (uint32_t)t.chunkOff.size());
    for (uint64_t o : t.chunkOff) { if (t.co64) wr64be(d, o); else wr32be(d, (uint32_t)o); }
    t.stco->data = d;
}

void trimTrack(Track& t) {
    const uint32_t n = t.keep;
    // stsz
    {
        auto& d = t.stsz->data;
        if (t.sampleSize) { put32be(&d[8], n); }
        else { put32be(&d[8], n); d.resize(12 + (size_t)n * 4); }
    }
    // stts
    {
        std::vector<uint8_t> d(8, 0);
        uint64_t left = n;
        uint32_t cnt = 0;
        std::vector<uint8_t> ent;
        for (auto& e : t.sttsE) {
            if (!left) break;
            uint32_t c = (uint32_t)std::min<uint64_t>(e.first, left);
            wr32be(ent, c); wr32be(ent, e.second);
            left -= c; cnt++;
        }
        std::copy(t.stts->data.begin(), t.stts->data.begin() + 4, d.begin());
        put32be(&d[4], cnt);
        d.insert(d.end(), ent.begin(), ent.end());
        t.stts->data = d;
    }
    // ctts (same layout as stts)
    if (t.ctts && t.ctts->data.size() >= 8) {
        const auto& od = t.ctts->data;
        uint32_t on = rd32be(od.data() + 4);
        if (od.size() >= 8 + (size_t)on * 8) {
            std::vector<uint8_t> d(od.begin(), od.begin() + 8), ent;
            uint64_t left = n;
            uint32_t cnt = 0;
            for (uint32_t i = 0; i < on && left; i++) {
                uint32_t c = rd32be(od.data() + 8 + (size_t)i * 8);
                uint32_t v = rd32be(od.data() + 12 + (size_t)i * 8);
                uint32_t take = (uint32_t)std::min<uint64_t>(c, left);
                wr32be(ent, take); wr32be(ent, v);
                left -= take; cnt++;
            }
            put32be(&d[4], cnt);
            d.insert(d.end(), ent.begin(), ent.end());
            t.ctts->data = d;
        }
    }
    // stss (sync samples)
    if (t.stss && t.stss->data.size() >= 8) {
        const auto& od = t.stss->data;
        uint32_t on = rd32be(od.data() + 4);
        if (od.size() >= 8 + (size_t)on * 4) {
            std::vector<uint8_t> d(od.begin(), od.begin() + 8), ent;
            uint32_t cnt = 0;
            for (uint32_t i = 0; i < on; i++) {
                uint32_t v = rd32be(od.data() + 8 + (size_t)i * 4);
                if (v <= n) { wr32be(ent, v); cnt++; }
            }
            put32be(&d[4], cnt);
            d.insert(d.end(), ent.begin(), ent.end());
            t.stss->data = d;
        }
    }
    // sdtp (one byte per sample)
    if (t.sdtp && t.sdtp->data.size() > 4 + (size_t)n) t.sdtp->data.resize(4 + (size_t)n);
    // stsc: rebuild per-chunk counts for the chunks still used
    {
        std::vector<Track::Sc> per;  // one entry per kept chunk (spc, desc)
        size_t sci = 0;
        for (uint32_t c = 0; c < t.chunksUsed; c++) {
            while (sci + 1 < t.stscE.size() && t.stscE[sci + 1].first - 1 <= c) sci++;
            per.push_back({c + 1, t.stscE[sci].spc, t.stscE[sci].desc});
        }
        if (!per.empty()) per.back().spc = t.lastChunkCount;
        std::vector<Track::Sc> runs;
        for (auto& p : per)
            if (runs.empty() || runs.back().spc != p.spc || runs.back().desc != p.desc) runs.push_back(p);
        std::vector<uint8_t> d(t.stsc->data.begin(), t.stsc->data.begin() + 4);
        wr32be(d, (uint32_t)runs.size());
        for (auto& r : runs) { wr32be(d, r.first); wr32be(d, r.spc); wr32be(d, r.desc); }
        t.stsc->data = d;
    }
    // chunk offsets (written back now so that the moov size is final before the layout is computed)
    t.chunkOff.resize(t.chunksUsed);
    storeChunkOffsets(t);
}

// header helpers for mvhd/tkhd/mdhd: returns pointers into data
struct TimeFields { uint32_t* timescale; uint64_t duration; size_t durOff; bool v1; uint32_t ts; };
bool getHdr(Node* n, size_t tsOffV0, size_t tsOffV1, TimeFields& f) {
    if (!n || n->data.size() < 20) return false;
    f.v1 = n->data[0] == 1;
    const uint8_t* d = n->data.data();
    if (!f.v1) { if (n->data.size() < tsOffV0 + 8) return false; f.ts = rd32be(d + tsOffV0); f.durOff = tsOffV0 + 4; f.duration = rd32be(d + f.durOff); }
    else { if (n->data.size() < tsOffV1 + 12) return false; f.ts = rd32be(d + tsOffV1); f.durOff = tsOffV1 + 4; f.duration = rd64be(d + f.durOff); }
    f.timescale = nullptr;
    return true;
}
void setDur(Node* n, const TimeFields& f, uint64_t dur) {
    if (!f.v1) put32be(&n->data[f.durOff], (uint32_t)std::min<uint64_t>(dur, 0xFFFFFFFFull));
    else put64be(&n->data[f.durOff], dur);
}

void updateDurations(Node& moov, std::vector<Track>& tracks) {
    Node* mvhd = child(moov, "mvhd");
    TimeFields mv;
    if (!getHdr(mvhd, 12, 20, mv) || !mv.ts) return;
    uint64_t maxDur = 0;
    for (Track& t : tracks) {
        if (!t.valid) continue;
        TimeFields md;
        if (!getHdr(t.mdhd, 12, 20, md) || !md.ts) continue;
        uint64_t mdur = mediaDuration(t, t.keep);
        setDur(t.mdhd, md, mdur);
        uint64_t tdur = (uint64_t)((long double)mdur * mv.ts / md.ts + 0.5L);
        // tkhd: v0 duration at 20, v1 at 28 (no timescale field) -> handle directly
        if (t.tkhd && t.tkhd->data.size() >= 24) {
            bool v1 = t.tkhd->data[0] == 1;
            if (!v1) put32be(&t.tkhd->data[20], (uint32_t)std::min<uint64_t>(tdur, 0xFFFFFFFFull));
            else if (t.tkhd->data.size() >= 36) put64be(&t.tkhd->data[28], tdur);
        }
        if (t.elst && t.elst->data.size() >= 8 && rd32be(t.elst->data.data() + 4) == 1) {
            bool v1 = t.elst->data[0] == 1;
            if (!v1 && t.elst->data.size() >= 20) put32be(&t.elst->data[8], (uint32_t)tdur);
            else if (v1 && t.elst->data.size() >= 28) put64be(&t.elst->data[8], tdur);
        }
        maxDur = std::max(maxDur, tdur);
    }
    setDur(mvhd, mv, maxDur);
}

}  // namespace

Report Mp4Process(const fs::path& in, const fs::path* outPath, const Context& ctx) {
    Report r;
    r.kind = FileKind::MP4;
    InFile f;
    if (!f.open(in)) { r.status = RepairStatus::Failed; r.error("common.cannot_open"); return r; }
    r.inputSize = f.size();
    if (f.size() < 16) { r.status = RepairStatus::Failed; r.error("mp4.too_small"); return r; }

    ScanResult sc = scanTop(f);
    auto& bx = sc.boxes;
    bool problems = false;

    int moovIdx = -1, mdatCount = 0, moofCount = 0;
    bool hasFtyp = false;
    for (size_t i = 0; i < bx.size(); i++) {
        if (bx[i].is("moov") && moovIdx < 0) moovIdx = (int)i;
        if (bx[i].is("mdat")) mdatCount++;
        if (bx[i].is("moof")) moofCount++;
        if (bx[i].is("ftyp")) hasFtyp = true;
    }
    if (!hasFtyp) r.warn("mp4.no_ftyp");
    r.info("mp4.boxes_found", {ToStr(bx.size())});

    if (sc.garbage) { problems = true; r.warn("mp4.garbage", {ToStr(sc.garbage)}); }
    if (sc.tailJunk) { problems = true; r.warn("mp4.tail_junk", {ToStr(sc.tailJunk)}); }
    for (auto& b : bx) {
        if (b.truncated) { problems = true; r.warn("mp4.box_truncated", {b.type, ToStr(b.size)}); }
        if (b.extended) { problems = true; r.warn("mp4.box_size_wrong", {b.type}); }
    }

    // ---- unrecoverable: no usable moov ----
    if (moovIdx < 0 || bx[moovIdx].truncated) {
        r.status = RepairStatus::Failed;
        if (mdatCount == 0 && moofCount == 0) r.error("mp4.no_media");
        else r.error(moovIdx < 0 ? "mp4.moov_missing" : "mp4.moov_truncated");
        return r;
    }

    const TopBox& mb = bx[moovIdx];
    if (mb.size > (512u << 20)) { r.status = RepairStatus::Failed; r.error("mp4.moov_too_big"); return r; }
    std::vector<uint8_t> moovBytes((size_t)mb.size);
    if (!f.readExact(mb.off, moovBytes.data(), moovBytes.size())) { r.status = RepairStatus::Failed; r.error("common.read_error"); return r; }
    std::vector<Node> top;
    if (!parseBoxes(moovBytes.data(), moovBytes.size(), top, 0) || top.size() != 1 || top[0].type != "moov") {
        r.status = RepairStatus::Failed;
        r.error("mp4.moov_corrupt");
        return r;
    }
    Node& moov = top[0];
    bool fragmented = child(moov, "mvex") != nullptr || moofCount > 0;

    uint64_t lostSamples = 0;
    int usableTracks = 0;
    std::vector<uint8_t> newMoov;

    // ===== fragmented MP4 =====
    std::vector<size_t> keepIdx;  // indices into boxes to write
    if (fragmented) {
        // keep everything before the first moof, then complete moof+mdat pairs only
        size_t i = 0;
        for (; i < bx.size() && !bx[i].is("moof"); i++) keepIdx.push_back(i);
        int pairs = 0, dropped = 0;
        while (i < bx.size()) {
            if (bx[i].is("moof") && i + 1 < bx.size() && bx[i + 1].is("mdat") && !bx[i + 1].truncated && !bx[i].truncated && !bx[i + 1].extended) {
                keepIdx.push_back(i); keepIdx.push_back(i + 1); pairs++; i += 2;
            } else {
                if (bx[i].is("moof") || bx[i].is("mdat")) dropped++;
                i++;
            }
        }
        // sidx/mfra offsets would be stale if anything was dropped
        bool anyDrop = dropped > 0 || sc.garbage || sc.tailJunk;
        if (anyDrop) {
            std::vector<size_t> k2;
            for (size_t x : keepIdx) if (!bx[x].is("sidx") && !bx[x].is("mfra")) k2.push_back(x);
            keepIdx = k2;
        }
        r.info("mp4.fragments", {ToStr(pairs)});
        if (dropped) { problems = true; r.warn("mp4.fragments_dropped", {ToStr(dropped)}); }
        if (pairs == 0) { r.status = RepairStatus::Failed; r.error("mp4.no_media"); return r; }
        if (!problems) {
            r.status = RepairStatus::Healthy;
            r.info("mp4.healthy");
            return r;
        }
        r.status = dropped ? RepairStatus::Partial : RepairStatus::Repaired;
    } else {
        // ===== classic MP4 =====
        std::vector<Region> regs;
        for (auto& b : bx) if (b.is("mdat")) regs.push_back({b.off + b.hdr, b.off + b.size});
        if (regs.empty()) { r.status = RepairStatus::Failed; r.error("mp4.no_media"); return r; }

        std::vector<Track> tracks;
        tracks.reserve(moov.kids.size());
        for (Node& k : moov.kids) {
            if (k.type != "trak") continue;
            Track t;
            if (parseTrack(k, t)) tracks.push_back(std::move(t));
            else { Track bad; bad.trak = &k; tracks.push_back(bad); r.warn("mp4.track_unreadable"); }
        }
        // Pointers into the tree stay valid: the tree is not restructured until after trimming.
        bool trimmed = false;
        for (Track& t : tracks) {
            if (!t.valid) continue;
            computeKeep(t, regs);
            if (t.keep < t.sampleCount) {
                trimmed = true;
                lostSamples += t.sampleCount - t.keep;
                r.warn("mp4.track_truncated", {ToStr(t.trackId), ToStr(t.keep), ToStr(t.sampleCount)});
            }
            if (t.keep > 0) usableTracks++;
        }
        if (!usableTracks && !tracks.empty()) {
            r.status = RepairStatus::Failed;
            r.error("mp4.no_complete_samples");
            return r;
        }
        if (tracks.empty()) { r.status = RepairStatus::Failed; r.error("mp4.no_tracks"); return r; }
        r.info("mp4.tracks", {ToStr(tracks.size())});

        if (trimmed) problems = true;
        if (!problems) {
            r.status = RepairStatus::Healthy;
            r.info("mp4.healthy");
            return r;
        }
        r.status = trimmed ? RepairStatus::Partial : RepairStatus::Repaired;

        if (outPath) {
            // 1) trim tables 2) drop empty tracks 3) durations
            for (Track& t : tracks) if (t.valid && t.keep < t.sampleCount && t.keep > 0) trimTrack(t);
            // tracks with no complete sample at all are replaced by an empty 'free' box
            for (Track& t : tracks) {
                if (t.valid && t.keep == 0) {
                    t.trak->type = "free";
                    t.trak->container = false;
                    t.trak->kids.clear();
                    t.trak->data.clear();
                    t.valid = false;
                }
            }
            updateDurations(moov, tracks);

            // 4) layout: keep order, replace moov, clamp mdat
            std::vector<uint8_t> tmp;
            serialize(moov, tmp);
            uint64_t newMoovSize = tmp.size();
            std::vector<uint64_t> newOff(bx.size(), 0), newSize(bx.size(), 0);
            uint64_t pos = 0;
            for (size_t i = 0; i < bx.size(); i++) {
                newOff[i] = pos;
                newSize[i] = ((int)i == moovIdx) ? newMoovSize : bx[i].size;
                pos += newSize[i];
            }
            // 5) shift chunk offsets
            bool overflow = false;
            for (Track& t : tracks) {
                if (!t.valid) continue;
                for (uint64_t& o : t.chunkOff) {
                    bool done = false;
                    for (size_t i = 0; i < bx.size(); i++) {
                        if (!bx[i].is("mdat")) continue;
                        if (o >= bx[i].off + bx[i].hdr && o < bx[i].off + bx[i].size) {
                            o = o - bx[i].off + newOff[i];
                            done = true;
                            break;
                        }
                    }
                    if (!done) { /* cannot happen for kept samples */ }
                    if (!t.co64 && o > 0xFFFFFFFFull) overflow = true;
                }
                storeChunkOffsets(t);
            }
            if (overflow) { r.status = RepairStatus::Failed; r.error("mp4.offset_overflow"); return r; }
            newMoov.clear();
            serialize(moov, newMoov);
            // sizes of untouched-but-fixed boxes are written below
            keepIdx.clear();
            for (size_t i = 0; i < bx.size(); i++) keepIdx.push_back(i);
        }
    }

    if (r.status == RepairStatus::Healthy) return r;
    r.info("mp4.needs_repair");
    if (!outPath) { r.status = RepairStatus::NeedsRepair; return r; }

    // ===== write output =====
    OutFile o;
    if (!o.open(*outPath)) { r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    uint64_t total = 0;
    for (size_t i : keepIdx) total += bx[i].size;
    o.setExpected(total);
    for (size_t i : keepIdx) {
        const TopBox& b = bx[i];
        if (!fragmented && (int)i == moovIdx) { o.write(newMoov); continue; }
        // header: rewrite so the size field matches the real size
        std::vector<uint8_t> h;
        if (b.hdr == 16) { wr32be(h, 1); h.insert(h.end(), b.type, b.type + 4); wr64be(h, b.size); }
        else { wr32be(h, (uint32_t)std::min<uint64_t>(b.size, 0xFFFFFFFFull)); h.insert(h.end(), b.type, b.type + 4); }
        if (b.hdr == 8 && b.size > 0xFFFFFFFFull) {  // cannot happen after truncation, but stay safe
            r.status = RepairStatus::Failed; r.error("mp4.offset_overflow"); o.close(); return r;
        }
        o.write(h);
        if (!o.copyFrom(f, b.off + b.hdr, b.size - b.hdr, ctx)) {
            o.close();
            r.status = ctx.cancelled() ? RepairStatus::Failed : RepairStatus::Failed;
            r.error(ctx.cancelled() ? "common.cancelled" : "common.cannot_write", {PathToUtf8(*outPath)});
            return r;
        }
    }
    if (!o.close()) { r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    if (r.status == RepairStatus::Partial && lostSamples) r.warn("mp4.lost_samples", {ToStr(lostSamples)});
    r.info("mp4.repair_done");
    ctx.report(1.0);
    return r;
}

}  // namespace trs
