// Matroska / WebM analysis and repair
//  - re-synchronises on damaged areas, trims half-written clusters
//  - rebuilds Segment size, SeekHead, Cues (index) and Duration
#include "binio.h"
#include "repair.h"
#include <algorithm>
#include <cstring>

namespace trs {
namespace {

enum : uint32_t {
    ID_EBML = 0x1A45DFA3, ID_SEGMENT = 0x18538067, ID_SEEKHEAD = 0x114D9B74, ID_INFO = 0x1549A966,
    ID_TRACKS = 0x1654AE6B, ID_CLUSTER = 0x1F43B675, ID_CUES = 0x1C53BB6B, ID_TAGS = 0x1254C367,
    ID_CHAPTERS = 0x1043A770, ID_ATTACH = 0x1941A469, ID_VOID = 0xEC, ID_CRC = 0xBF,
    ID_TIMECODE = 0xE7, ID_SIMPLEBLOCK = 0xA3, ID_BLOCKGROUP = 0xA0, ID_BLOCK = 0xA1,
    ID_POSITION = 0xA7, ID_PREVSIZE = 0xAB, ID_SILENT = 0x5854, ID_ENCBLOCK = 0xAF,
    ID_DURATION = 0x4489, ID_TRACKENTRY = 0xAE, ID_TRACKNUM = 0xD7, ID_TRACKTYPE = 0x83,
    ID_REFBLOCK = 0xFB, ID_BLOCKDUR = 0x9B
};

bool readId(const uint8_t* p, size_t n, uint32_t& id, int& len) {
    if (!n || !p[0]) return false;
    int l = 1;
    uint8_t m = 0x80;
    while (!(p[0] & m)) { m >>= 1; l++; }
    if (l > 4 || (size_t)l > n) return false;
    uint32_t v = 0;
    for (int i = 0; i < l; i++) v = (v << 8) | p[i];
    id = v; len = l;
    return true;
}
bool readSize(const uint8_t* p, size_t n, uint64_t& sz, int& len, bool& unknown) {
    if (!n || !p[0]) return false;
    int l = 1;
    uint8_t m = 0x80;
    while (!(p[0] & m)) { m >>= 1; l++; }
    if ((size_t)l > n || l > 8) return false;
    uint64_t v = p[0] & (m - 1);
    bool allOnes = (v == (uint64_t)(m - 1));
    for (int i = 1; i < l; i++) { v = (v << 8) | p[i]; if (p[i] != 0xFF) allOnes = false; }
    sz = v; len = l; unknown = allOnes;
    return true;
}

struct Elem {
    uint32_t id = 0;
    uint64_t off = 0, size = 0;
    int hdr = 0;
    bool unknown = false;
    uint64_t end() const { return off + hdr + size; }
};

bool readElem(InFile& f, uint64_t off, Elem& e) {
    uint8_t b[12];
    size_t n = f.readAt(off, b, sizeof b);
    if (!n) return false;
    int il = 0, sl = 0;
    uint32_t id;
    if (!readId(b, n, id, il)) return false;
    uint64_t sz; bool unk;
    if (!readSize(b + il, n - il, sz, sl, unk)) return false;
    e.id = id; e.off = off; e.hdr = il + sl; e.size = unk ? 0 : sz; e.unknown = unk;
    return true;
}

bool isLevel1(uint32_t id) {
    return id == ID_CLUSTER || id == ID_CUES || id == ID_TAGS || id == ID_CHAPTERS || id == ID_ATTACH ||
           id == ID_SEEKHEAD || id == ID_INFO || id == ID_TRACKS;
}
bool isClusterChild(uint32_t id) {
    return id == ID_TIMECODE || id == ID_SIMPLEBLOCK || id == ID_BLOCKGROUP || id == ID_POSITION || id == ID_PREVSIZE ||
           id == ID_SILENT || id == ID_ENCBLOCK || id == ID_VOID || id == ID_CRC;
}

bool findNextCluster(InFile& f, uint64_t from, uint64_t* found) {
    const size_t blk = 1 << 20;
    std::vector<uint8_t> b(blk + 16);
    uint64_t pos = from;
    while (pos + 5 < f.size()) {
        size_t got = f.readAt(pos, b.data(), b.size());
        if (got < 5) return false;
        for (size_t i = 0; i + 4 <= got && i < blk; i++) {
            if (b[i] != 0x1F || b[i + 1] != 0x43 || b[i + 2] != 0xB6 || b[i + 3] != 0x75) continue;
            Elem e;
            if (!readElem(f, pos + i, e)) continue;
            uint64_t cdata = e.off + e.hdr;
            if (cdata >= f.size()) continue;
            Elem c;
            if (!readElem(f, cdata, c)) continue;
            if (!isClusterChild(c.id) || c.unknown) continue;
            if (c.id == ID_TIMECODE && (c.size < 1 || c.size > 8)) continue;
            *found = pos + i;
            return true;
        }
        if (got <= blk) break;
        pos += blk;
    }
    return false;
}

uint64_t readUInt(InFile& f, uint64_t off, uint64_t len) {
    uint8_t b[8] = {0};
    if (len > 8) len = 8;
    f.readAt(off, b, (size_t)len);
    uint64_t v = 0;
    for (uint64_t i = 0; i < len; i++) v = (v << 8) | b[i];
    return v;
}

struct KeyCand { uint32_t track; int64_t time; uint64_t rel; };
struct ClusterRec {
    uint64_t dataOff = 0, dataLen = 0;
    uint64_t timecode = 0;
    bool skipCrc = false;
    std::vector<KeyCand> keys;
};
struct Extra { uint64_t off, len; uint32_t id; };

// Parses the block header at element e (SimpleBlock or Block payload start). Returns false if invalid.
bool parseBlockHdr(InFile& f, uint64_t payload, uint64_t payloadLen, uint32_t& track, int16_t& rel, uint8_t& flags) {
    uint8_t b[12];
    size_t n = f.readAt(payload, b, std::min<uint64_t>(sizeof b, payloadLen));
    if (n < 4) return false;
    uint64_t tn; int l; bool unk;
    if (!readSize(b, n, tn, l, unk) || unk) return false;
    if ((size_t)l + 3 > n) return false;
    track = (uint32_t)tn;
    rel = (int16_t)((b[l] << 8) | b[l + 1]);
    flags = b[l + 2];
    return true;
}

void putVint8(std::vector<uint8_t>& v, uint64_t x) { v.push_back(0x01); for (int i = 6; i >= 0; i--) v.push_back((uint8_t)((x >> (8 * i)) & 0xFF)); }
void putUInt8(std::vector<uint8_t>& v, uint64_t x) { for (int i = 7; i >= 0; i--) v.push_back((uint8_t)((x >> (8 * i)) & 0xFF)); }
void putId(std::vector<uint8_t>& v, uint32_t id) {
    int l = id > 0xFFFFFF ? 4 : id > 0xFFFF ? 3 : id > 0xFF ? 2 : 1;
    for (int i = l - 1; i >= 0; i--) v.push_back((uint8_t)((id >> (8 * i)) & 0xFF));
}

}  // namespace

Report MkvProcess(const fs::path& in, const fs::path* outPath, const Context& ctx) {
    Report r;
    r.kind = FileKind::MKV;
    InFile f;
    if (!f.open(in)) { r.status = RepairStatus::Failed; r.error("common.cannot_open"); return r; }
    const uint64_t fsz = f.size();
    r.inputSize = fsz;

    Elem eb;
    if (!readElem(f, 0, eb) || eb.id != ID_EBML || eb.unknown || eb.end() > fsz) {
        r.status = RepairStatus::Failed; r.error("mkv.bad_header"); return r;
    }
    Elem seg;
    if (!readElem(f, eb.end(), seg) || seg.id != ID_SEGMENT) {
        r.status = RepairStatus::Failed; r.error("mkv.no_segment"); return r;
    }
    const uint64_t segData = seg.off + seg.hdr;
    bool problems = false, dataLost = false;
    if (seg.unknown) { problems = true; r.warn("mkv.segment_unknown_size"); }
    else if (segData + seg.size > fsz) { problems = true; r.warn("mkv.segment_truncated"); }
    else if (segData + seg.size < fsz) { problems = true; r.warn("mkv.trailing_data", {ToStr(fsz - segData - seg.size)}); }

    std::vector<ClusterRec> clusters;
    std::vector<uint8_t> infoRaw, tracksRaw;
    bool haveInfo = false, haveTracks = false, haveCues = false, haveDuration = false;
    std::vector<Extra> extras;
    uint64_t garbage = 0;
    int64_t maxTime = 0;
    uint64_t pos = segData;

    const uint64_t scanEnd = fsz;
    uint64_t lastProgress = 0;
    while (pos < scanEnd) {
        if (ctx.cancelled()) { r.status = RepairStatus::Failed; r.error("common.cancelled"); return r; }
        if (pos - lastProgress > (8u << 20)) { ctx.report(0.5 * (double)pos / (double)fsz); lastProgress = pos; }
        Elem e;
        bool ok = readElem(f, pos, e);
        if (ok && !(isLevel1(e.id) || e.id == ID_VOID || e.id == ID_CRC)) ok = false;
        if (ok && e.id != ID_CLUSTER && (e.unknown || e.end() > fsz)) {
            // non-cluster element cut off by the end of file
            if (e.id == ID_TRACKS || e.id == ID_INFO) { problems = true; r.warn("mkv.header_truncated"); }
            problems = true; dataLost = true;
            break;
        }
        if (!ok) {
            problems = true; dataLost = true;
            uint64_t nx;
            if (findNextCluster(f, pos + 1, &nx)) { garbage += nx - pos; pos = nx; r.warn("mkv.resync", {ToStr(pos)}); }
            else { garbage += fsz - pos; pos = fsz; }
            continue;
        }
        switch (e.id) {
            case ID_INFO:
                if (!haveInfo) {
                    haveInfo = true;
                    infoRaw.resize((size_t)e.size);
                    f.readAt(e.off + e.hdr, infoRaw.data(), infoRaw.size());
                }
                pos = e.end();
                break;
            case ID_TRACKS:
                if (!haveTracks) {
                    haveTracks = true;
                    tracksRaw.resize((size_t)e.size);
                    f.readAt(e.off + e.hdr, tracksRaw.data(), tracksRaw.size());
                }
                pos = e.end();
                break;
            case ID_CUES: haveCues = true; pos = e.end(); break;
            case ID_SEEKHEAD: case ID_VOID: case ID_CRC: pos = e.end(); break;
            case ID_TAGS: case ID_CHAPTERS: case ID_ATTACH:
                extras.push_back({e.off, e.end() - e.off, e.id});
                pos = e.end();
                break;
            case ID_CLUSTER: {
                ClusterRec c;
                c.dataOff = e.off + e.hdr;
                uint64_t limit = e.unknown ? fsz : std::min<uint64_t>(c.dataOff + e.size, fsz);
                uint64_t declaredEnd = e.unknown ? 0 : c.dataOff + e.size;
                uint64_t p = c.dataOff, lastGood = c.dataOff;
                bool clean = true, firstChild = true, firstIsCrc = false;
                while (p < limit) {
                    Elem ch;
                    if (!readElem(f, p, ch)) { clean = false; break; }
                    if (ch.id == ID_CLUSTER || (isLevel1(ch.id) && ch.id != ID_CLUSTER)) {
                        if (!e.unknown) clean = false;
                        break;
                    }
                    if (!isClusterChild(ch.id) || ch.unknown) { clean = false; break; }
                    uint64_t cend = ch.end();
                    if (cend > limit) { clean = false; break; }
                    if (firstChild && ch.id == ID_CRC) firstIsCrc = true;
                    firstChild = false;
                    uint64_t payload = ch.off + ch.hdr;
                    if (ch.id == ID_TIMECODE) c.timecode = readUInt(f, payload, ch.size);
                    else if (ch.id == ID_SIMPLEBLOCK) {
                        uint32_t tn; int16_t rel; uint8_t fl;
                        if (parseBlockHdr(f, payload, ch.size, tn, rel, fl)) {
                            int64_t t = (int64_t)c.timecode + rel;
                            maxTime = std::max(maxTime, t);
                            if ((fl & 0x80) && c.keys.size() < 8) {
                                bool seen = false;
                                for (auto& k : c.keys) if (k.track == tn) seen = true;
                                if (!seen) c.keys.push_back({tn, t, ch.off - c.dataOff});
                            }
                        }
                    } else if (ch.id == ID_BLOCKGROUP) {
                        uint64_t q = payload;
                        bool hasRef = false;
                        uint32_t tn = 0; int16_t rel = 0; uint8_t fl = 0;
                        bool gotBlock = false;
                        int64_t dur = 0;
                        while (q < cend) {
                            Elem g;
                            if (!readElem(f, q, g) || g.unknown || g.end() > cend) break;
                            if (g.id == ID_BLOCK) gotBlock = parseBlockHdr(f, g.off + g.hdr, g.size, tn, rel, fl);
                            else if (g.id == ID_REFBLOCK) hasRef = true;
                            else if (g.id == ID_BLOCKDUR) dur = (int64_t)readUInt(f, g.off + g.hdr, g.size);
                            q = g.end();
                        }
                        if (gotBlock) {
                            int64_t t = (int64_t)c.timecode + rel;
                            maxTime = std::max(maxTime, t + dur);
                            if (!hasRef && c.keys.size() < 8) {
                                bool seen = false;
                                for (auto& k : c.keys) if (k.track == tn) seen = true;
                                if (!seen) c.keys.push_back({tn, t, ch.off - c.dataOff});
                            }
                        }
                    }
                    p = cend;
                    lastGood = cend;
                }
                c.dataLen = lastGood - c.dataOff;
                bool reachedDeclared = !e.unknown && p == declaredEnd;
                bool intact = clean && (e.unknown || reachedDeclared);
                c.skipCrc = firstIsCrc && !intact;   // a shortened cluster invalidates its CRC-32 child
                if (c.dataLen <= (c.skipCrc ? 6u : 0u)) {
                    problems = true; dataLost = true;
                    r.warn("mkv.cluster_dropped");
                } else {
                    if (!intact) {
                        problems = true; dataLost = true;
                        r.warn("mkv.cluster_truncated", {ToStr(c.timecode)});
                    }
                    clusters.push_back(std::move(c));
                }
                if (reachedDeclared || (e.unknown && p >= limit)) pos = p;
                else if (e.unknown && clean) pos = p;      // unknown-size cluster ended at the next level-1 element
                else {
                    uint64_t nx;
                    if (findNextCluster(f, lastGood > pos ? lastGood : pos + 1, &nx)) {
                        garbage += nx - lastGood; pos = nx;
                    } else { garbage += fsz - lastGood; pos = fsz; }
                }
                break;
            }
            default: pos = e.end(); break;
        }
    }
    if (garbage) r.warn("mkv.garbage", {ToStr(garbage)});

    if (!haveTracks) { r.status = RepairStatus::Failed; r.error("mkv.no_tracks"); return r; }
    if (clusters.empty()) { r.status = RepairStatus::Failed; r.error("mkv.no_clusters"); return r; }

    // Duration present?
    {
        size_t p = 0;
        while (p < infoRaw.size()) {
            uint32_t id; int il; uint64_t sz; int sl; bool unk;
            if (!readId(&infoRaw[p], infoRaw.size() - p, id, il)) break;
            if (!readSize(&infoRaw[p + il], infoRaw.size() - p - il, sz, sl, unk) || unk) break;
            if (p + il + sl + sz > infoRaw.size()) break;
            if (id == ID_DURATION && sz >= 4) haveDuration = true;
            p += il + sl + (size_t)sz;
        }
    }
    if (!haveInfo) { problems = true; r.warn("mkv.no_info"); }
    if (!haveCues) { problems = true; r.warn("mkv.no_cues"); }
    if (!haveDuration) { problems = true; r.warn("mkv.no_duration"); }
    r.info("mkv.clusters", {ToStr(clusters.size())});

    if (!problems) { r.status = RepairStatus::Healthy; r.info("mkv.healthy"); ctx.report(1.0); return r; }
    r.info("mkv.needs_repair");
    if (!outPath) { r.status = RepairStatus::NeedsRepair; return r; }

    // ---- choose the track used for the index: first video track, else first track ----
    uint32_t cueTrack = 0, firstTrack = 0;
    {
        size_t p = 0;
        while (p < tracksRaw.size()) {
            uint32_t id; int il; uint64_t sz; int sl; bool unk;
            if (!readId(&tracksRaw[p], tracksRaw.size() - p, id, il)) break;
            if (!readSize(&tracksRaw[p + il], tracksRaw.size() - p - il, sz, sl, unk) || unk) break;
            size_t body = p + il + sl;
            if (body + sz > tracksRaw.size()) break;
            if (id == ID_TRACKENTRY) {
                size_t q = body;
                uint32_t num = 0, type = 0;
                while (q < body + sz) {
                    uint32_t cid; int cil; uint64_t csz; int csl; bool cu;
                    if (!readId(&tracksRaw[q], body + sz - q, cid, cil)) break;
                    if (!readSize(&tracksRaw[q + cil], body + sz - q - cil, csz, csl, cu) || cu) break;
                    size_t cb = q + cil + csl;
                    if (cb + csz > body + sz) break;
                    uint64_t v = 0;
                    for (size_t i = 0; i < csz && i < 8; i++) v = (v << 8) | tracksRaw[cb + i];
                    if (cid == ID_TRACKNUM) num = (uint32_t)v;
                    if (cid == ID_TRACKTYPE) type = (uint32_t)v;
                    q = cb + (size_t)csz;
                }
                if (!firstTrack) firstTrack = num;
                if (type == 1 && !cueTrack) cueTrack = num;
            }
            p = body + (size_t)sz;
        }
        if (!cueTrack) cueTrack = firstTrack;
    }

    // ---- new Info element ----
    std::vector<uint8_t> infoPayload;
    if (haveInfo) {
        size_t p = 0;
        while (p < infoRaw.size()) {
            uint32_t id; int il; uint64_t sz; int sl; bool unk;
            if (!readId(&infoRaw[p], infoRaw.size() - p, id, il)) break;
            if (!readSize(&infoRaw[p + il], infoRaw.size() - p - il, sz, sl, unk) || unk) break;
            size_t total = il + sl + (size_t)sz;
            if (p + total > infoRaw.size()) break;
            if (id != ID_DURATION) infoPayload.insert(infoPayload.end(), infoRaw.begin() + p, infoRaw.begin() + p + total);
            p += total;
        }
    } else {
        const uint8_t ts[] = {0x2A, 0xD7, 0xB1, 0x83, 0x0F, 0x42, 0x40};
        infoPayload.insert(infoPayload.end(), ts, ts + sizeof ts);
    }
    {
        double d = (double)maxTime;
        uint64_t bits; std::memcpy(&bits, &d, 8);
        infoPayload.push_back(0x44); infoPayload.push_back(0x89); infoPayload.push_back(0x88);
        putUInt8(infoPayload, bits);
    }
    std::vector<uint8_t> infoEl;
    putId(infoEl, ID_INFO); putVint8(infoEl, infoPayload.size());
    infoEl.insert(infoEl.end(), infoPayload.begin(), infoPayload.end());

    std::vector<uint8_t> tracksEl;
    putId(tracksEl, ID_TRACKS); putVint8(tracksEl, tracksRaw.size());
    tracksEl.insert(tracksEl.end(), tracksRaw.begin(), tracksRaw.end());

    // ---- layout (offsets relative to segment data) ----
    struct Item { uint32_t id; uint64_t size; };
    std::vector<Item> head;  // elements after the SeekHead: Info, Tracks, extras
    head.push_back({ID_INFO, infoEl.size()});
    head.push_back({ID_TRACKS, tracksEl.size()});
    for (auto& x : extras) head.push_back({x.id, x.len});
    const size_t seekEntries = head.size() + 1;  // + Cues
    const uint64_t seekSize = 4 + 2 + seekEntries * 21;
    std::vector<uint64_t> headPos;
    uint64_t cur = seekSize;
    for (auto& h : head) { headPos.push_back(cur); cur += h.size; }
    std::vector<uint64_t> clusterPos;
    uint64_t clusterBytes = 0;
    for (auto& c : clusters) {
        clusterPos.push_back(cur + clusterBytes);
        clusterBytes += 12 + c.dataLen - (c.skipCrc ? 6 : 0);
    }
    cur += clusterBytes;
    const uint64_t cuesPos = cur;
    struct Cue { int64_t time; uint64_t cpos, rel; };
    std::vector<Cue> cues;
    for (size_t i = 0; i < clusters.size(); i++) {
        for (auto& k : clusters[i].keys) {
            if (k.track != cueTrack) continue;
            uint64_t rel = k.rel - (clusters[i].skipCrc ? 6 : 0);
            cues.push_back({k.time, clusterPos[i], rel});
            break;
        }
    }
    const uint64_t cuesSize = 4 + 8 + cues.size() * 38;
    const uint64_t segSize = cuesPos + cuesSize;

    OutFile o;
    if (!o.open(*outPath)) { r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    o.setExpected(eb.end() + 12 + segSize);
    // EBML header (raw)
    if (!o.copyFrom(f, 0, eb.end(), ctx)) { o.close(); r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    {
        std::vector<uint8_t> h;
        putId(h, ID_SEGMENT); putVint8(h, segSize);
        o.write(h);
    }
    // SeekHead
    {
        std::vector<uint8_t> s;
        putId(s, ID_SEEKHEAD);
        s.push_back(0x40 | (uint8_t)((seekEntries * 21) >> 8)); s.push_back((uint8_t)((seekEntries * 21) & 0xFF));
        auto entry = [&](uint32_t id, uint64_t p) {
            s.push_back(0x4D); s.push_back(0xBB); s.push_back(0x92);
            s.push_back(0x53); s.push_back(0xAB); s.push_back(0x84); putId(s, id);
            s.push_back(0x53); s.push_back(0xAC); s.push_back(0x88); putUInt8(s, p);
        };
        for (size_t i = 0; i < head.size(); i++) entry(head[i].id, headPos[i]);
        entry(ID_CUES, cuesPos);
        o.write(s);
    }
    o.write(infoEl);
    o.write(tracksEl);
    for (auto& x : extras) if (!o.copyFrom(f, x.off, x.len, ctx)) { o.close(); r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    for (auto& c : clusters) {
        uint64_t skip = c.skipCrc ? 6 : 0;
        std::vector<uint8_t> h;
        putId(h, ID_CLUSTER); putVint8(h, c.dataLen - skip);
        o.write(h);
        if (!o.copyFrom(f, c.dataOff + skip, c.dataLen - skip, ctx)) {
            o.close();
            r.status = RepairStatus::Failed;
            r.error(ctx.cancelled() ? "common.cancelled" : "common.cannot_write", {PathToUtf8(*outPath)});
            return r;
        }
    }
    {
        std::vector<uint8_t> c;
        putId(c, ID_CUES); putVint8(c, cues.size() * 38);
        for (auto& q : cues) {
            c.push_back(0xBB); c.push_back(0xA4);
            c.push_back(0xB3); c.push_back(0x88); putUInt8(c, (uint64_t)q.time);
            c.push_back(0xB7); c.push_back(0x98);
            c.push_back(0xF7); c.push_back(0x82); c.push_back((uint8_t)(cueTrack >> 8)); c.push_back((uint8_t)cueTrack);
            c.push_back(0xF1); c.push_back(0x88); putUInt8(c, q.cpos);
            c.push_back(0xF0); c.push_back(0x88); putUInt8(c, q.rel);
        }
        o.write(c);
    }
    if (!o.close()) { r.status = RepairStatus::Failed; r.error("common.cannot_write", {PathToUtf8(*outPath)}); return r; }
    r.status = dataLost ? RepairStatus::Partial : RepairStatus::Repaired;
    r.info("mkv.repair_done", {ToStr(clusters.size()), ToStr(cues.size())});
    ctx.report(1.0);
    return r;
}

}  // namespace trs
