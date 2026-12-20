#include "repair.h"
#include "binio.h"
#include <algorithm>
#include <cstring>
#include <system_error>

namespace trs {

FileKind DetectKind(const fs::path& file) {
    InFile f;
    if (!f.open(file)) return FileKind::Unknown;
    uint8_t h[16] = {0};
    size_t n = f.readAt(0, h, sizeof h);
    if (n >= 4 && h[0] == 0x1A && h[1] == 0x45 && h[2] == 0xDF && h[3] == 0xA3) return FileKind::MKV;
    if (n >= 4 && h[0] == 'P' && h[1] == 'K' && (h[2] == 3 || h[2] == 5 || h[2] == 7) && (h[3] == 4 || h[3] == 6 || h[3] == 8)) return FileKind::ZIP;
    if (n >= 6 && std::memcmp(h, "7z\xBC\xAF\x27\x1C", 6) == 0) return FileKind::SevenZip;
    if (n >= 7 && std::memcmp(h, "Rar!\x1A\x07", 6) == 0) return FileKind::RAR;
    if (n >= 8) {
        static const char* known[] = {"ftyp", "moov", "mdat", "free", "skip", "wide", "styp", "moof", "pnot", "junk", "uuid"};
        for (const char* k : known)
            if (std::memcmp(h + 4, k, 4) == 0) return FileKind::MP4;
    }
    // Fall back to the extension (needed when the header itself is damaged)
    std::string ext = PathToUtf8(file.extension());
    for (auto& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext == ".mp4" || ext == ".m4v" || ext == ".mov" || ext == ".m4a") return FileKind::MP4;
    if (ext == ".mkv" || ext == ".webm" || ext == ".mka") return FileKind::MKV;
    if (ext == ".zip" || ext == ".jar" || ext == ".docx" || ext == ".xlsx" || ext == ".pptx" || ext == ".apk") return FileKind::ZIP;
    return FileKind::Unknown;
}

std::string KindName(FileKind k) {
    switch (k) {
        case FileKind::MP4: return "MP4";
        case FileKind::MKV: return "MKV";
        case FileKind::ZIP: return "ZIP";
        case FileKind::SevenZip: return "7z";
        case FileKind::RAR: return "RAR";
        default: return "?";
    }
}

static Report Unsupported(FileKind k, uint64_t size) {
    Report r;
    r.kind = k;
    r.inputSize = size;
    r.status = RepairStatus::Unsupported;
    if (k == FileKind::SevenZip) r.warn("common.unsupported_7z");
    else if (k == FileKind::RAR) r.warn("common.unsupported_rar");
    else r.warn("common.unsupported_type");
    return r;
}

static bool SameFile(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::exists(b, ec) && fs::equivalent(a, b, ec)) return true;
    return false;
}

Report Analyze(const fs::path& in, const Context& ctx) {
    std::error_code ec;
    if (!fs::is_regular_file(in, ec)) {
        Report r; r.status = RepairStatus::Failed; r.error("common.cannot_open"); return r;
    }
    FileKind k = DetectKind(in);
    uint64_t sz = (uint64_t)fs::file_size(in, ec);
    switch (k) {
        case FileKind::MP4: return Mp4Process(in, nullptr, ctx);
        case FileKind::MKV: return MkvProcess(in, nullptr, ctx);
        case FileKind::ZIP: return ZipProcess(in, nullptr, RepairOptions{}, ctx);
        default: return Unsupported(k, sz);
    }
}

Report Repair(const fs::path& in, const fs::path& out, const RepairOptions& opt, const Context& ctx) {
    std::error_code ec;
    if (!fs::is_regular_file(in, ec)) {
        Report r; r.status = RepairStatus::Failed; r.error("common.cannot_open"); return r;
    }
    if (SameFile(in, out) || in.lexically_normal() == out.lexically_normal()) {
        Report r; r.status = RepairStatus::Failed; r.error("common.output_same_as_input"); return r;
    }
    FileKind k = DetectKind(in);
    uint64_t sz = (uint64_t)fs::file_size(in, ec);
    if (k != FileKind::MP4 && k != FileKind::MKV && k != FileKind::ZIP) return Unsupported(k, sz);

    // Write to a temporary ".part" file and rename on success, so a failed run never leaves a broken output.
    fs::path part = out;
    part += ".part";
    fs::remove(part, ec);

    Report r;
    if (k == FileKind::MP4) r = Mp4Process(in, &part, ctx);
    else if (k == FileKind::MKV) r = MkvProcess(in, &part, ctx);
    else r = ZipProcess(in, &part, opt, ctx);

    bool produced = fs::exists(part, ec);
    if (produced && (r.status == RepairStatus::Repaired || r.status == RepairStatus::Partial)) {
        fs::remove(out, ec);
        fs::rename(part, out, ec);
        if (ec) {
            r.status = RepairStatus::Failed;
            r.error("common.cannot_write", {PathToUtf8(out)});
            fs::remove(part, ec);
        } else {
            r.outputPath = out;
            r.outputSize = (uint64_t)fs::file_size(out, ec);
        }
    } else if (produced) {
        fs::remove(part, ec);
    }
    return r;
}

fs::path UniqueOutputPath(const fs::path& in, const fs::path& outDir) {
    fs::path dir = outDir.empty() ? in.parent_path() : outDir;
    std::string stem = PathToUtf8(in.stem());
    std::string ext = PathToUtf8(in.extension());
    std::error_code ec;
    for (int i = 1; i < 10000; i++) {
        std::string name = stem + ".repaired" + (i > 1 ? " (" + std::to_string(i) + ")" : "") + ext;
        fs::path p = dir / PathFromUtf8(name);
        if (!fs::exists(p, ec)) return p;
    }
    return dir / PathFromUtf8(stem + ".repaired" + ext);
}

}  // namespace trs
