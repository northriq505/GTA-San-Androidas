// Standalone unit test for ModLoader V2 (img_archive).
//
// Builds a small synthetic VER2 .img in a temp dir plus fake mod folders,
// then checks directory patching, data redirect, zero padding, cross-entry
// reads and MapViewOfFile patching. No game assets are used.
//
// Optionally also parses a REAL archive header dump: pass the path to a file
// containing the first >=1 MB of a real VER2 .img (e.g. the first 1 MB of
// models/gta3.img, which holds the whole 522,120-byte directory). Only the
// directory is checked there (the file is truncated, so data reads are not
// attempted).
//
// Build + run (from the repo root):
//   g++ -std=c++17 -I host/src/win32 host/src/win32/img_archive.cpp
//       host/src/win32/img_archive_test.cpp -o /tmp/img_archive_test
//   /tmp/img_archive_test [path/to/real-img-header.bin]
//
// Exit code 0 = all checks passed.

#include "img_archive.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace ma::host::win32;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    } else {
        std::fprintf(stderr, "ok: %s\n", what.c_str());
    }
}

void write_u32le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

uint32_t read_u32le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// Fake provider: returns whatever files are in <root>/<mod>/<archive>.img/,
// in directory-iteration order grouped by mod name (sorted, so later mods
// come later and win in the map).
struct FakeProvider : ImgModProvider {
    std::filesystem::path root;
    std::vector<ImgModFile> list(const std::string& archive_lower) override {
        std::vector<ImgModFile> out;
        std::vector<std::filesystem::path> mods;
        std::error_code ec;
        for (auto it = std::filesystem::directory_iterator(root, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            if (it->is_directory()) mods.push_back(it->path());
        }
        std::sort(mods.begin(), mods.end());
        for (auto& mod : mods) {
            auto folder = mod / archive_lower;
            std::error_code ec2;
            if (!std::filesystem::is_directory(folder, ec2)) continue;
            for (auto it = std::filesystem::directory_iterator(folder, ec2);
                 !ec2 && it != std::filesystem::directory_iterator(); it.increment(ec2)) {
                std::error_code ec3;
                if (!it->is_regular_file(ec3)) continue;
                out.push_back(ImgModFile{mod.filename().string(), it->path().filename().string(), it->path(),
                                         static_cast<uint64_t>(it->file_size(ec3))});
            }
        }
        return out;
    }
};

void write_file(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

std::vector<uint8_t> filled(size_t n, uint8_t byte) { return std::vector<uint8_t>(n, byte); }

bool all_eq(const uint8_t* p, size_t n, uint8_t byte) {
    for (size_t i = 0; i < n; ++i) {
        if (p[i] != byte) return false;
    }
    return true;
}

struct SynthArchive {
    std::filesystem::path path;
    int fd = -1;
    // entry offsets in sectors: aaa 1 (5), bbb 6 (3), ccc 9 (8), ddd 17 (2)
    static constexpr uint64_t kAaa = 1 * 2048;
    static constexpr uint64_t kBbb = 6 * 2048;
    static constexpr uint64_t kCcc = 9 * 2048;
    static constexpr uint64_t kDdd = 17 * 2048;
    static constexpr uint64_t kFileSize = 19 * 2048;
};

SynthArchive build_synth(const std::filesystem::path& dir) {
    // Directory: 4 entries. Names carry non-zero garbage after the NUL,
    // like the real gta3.img (parser must split at the first NUL).
    std::vector<uint8_t> img(SynthArchive::kFileSize, 0);
    std::memcpy(img.data(), "VER2", 4);
    write_u32le(img.data() + 4, 4);
    struct Ent { const char* name; uint32_t off, size; uint8_t fill; };
    const Ent ents[4] = {{"aaa.dff", 1, 5, 0xA0}, {"bbb.txd", 6, 3, 0xB0},
                         {"ccc.col", 9, 8, 0xC0}, {"ddd.ifp", 17, 2, 0xD0}};
    for (int i = 0; i < 4; ++i) {
        uint8_t* e = img.data() + 8 + 32 * i;
        write_u32le(e, ents[i].off);
        write_u32le(e + 4, ents[i].size);
        std::memset(e + 8, 0xAB, 24); // garbage after the NUL
        std::memcpy(e + 8, ents[i].name, std::strlen(ents[i].name) + 1); // incl. the NUL
        std::fill(img.begin() + static_cast<std::ptrdiff_t>(ents[i].off * 2048),
                  img.begin() + static_cast<std::ptrdiff_t>((ents[i].off + ents[i].size) * 2048),
                  ents[i].fill);
    }
    auto path = dir / "test.img";
    write_file(path, img);
    SynthArchive a;
    a.path = path;
    a.fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    return a;
}

int test_synth(const std::filesystem::path& tmp) {
    auto root = tmp / "mods";
    // zeta wins over alpha for bbb.txd (later alphabet wins).
    write_file(root / "alpha" / "test.img" / "bbb.txd", filled(100, 0xE0));
    write_file(root / "zeta" / "test.img" / "bbb.txd", filled(7000, 0xE1));
    write_file(root / "zeta" / "test.img" / "ccc.col", filled(1000, 0xE2));
    write_file(root / "zeta" / "test.img" / "AAA.DFF", filled(2048, 0xE3)); // case-insensitive
    write_file(root / "zeta" / "test.img" / "newentry.dff", filled(10, 0xE4)); // no such entry

    auto arc_path = tmp / "test.img";
    auto arc_file = build_synth(tmp);
    FakeProvider provider;
    provider.root = root;
    auto arc = ImgArchive::open(arc_path, "test.img", "test.img", provider);
    check(arc != nullptr, "synthetic archive parses");
    if (!arc) return 1;
    check(arc->entry_count() == 4, "entry_count == 4");
    check(arc->replaced_count() == 3, "replaced_count == 3 (aaa, bbb, ccc; newentry skipped)");

    int fd = arc_file.fd;
    std::vector<uint8_t> buf(64 * 1024);

    // Directory read: sizes patched (bbb 7000 B -> 4 sectors, ccc 1000 B ->
    // 1 sector, aaa 2048 B -> 1 sector), ddd unchanged at 2 sectors.
    ssize_t n = arc->read(fd, 0, buf.data(), 136);
    check(n == 136, "directory read returns 136 bytes");
    check(std::memcmp(buf.data(), "VER2", 4) == 0, "directory header still VER2");
    check(read_u32le(buf.data() + 4) == 4, "directory count still 4");
    check(read_u32le(buf.data() + 8 + 0 * 32 + 4) == 1, "aaa size patched 5 -> 1 sectors");
    check(read_u32le(buf.data() + 8 + 1 * 32 + 4) == 4, "bbb size patched 3 -> 4 sectors");
    check(read_u32le(buf.data() + 8 + 2 * 32 + 4) == 1, "ccc size patched 8 -> 1 sector");
    check(read_u32le(buf.data() + 8 + 3 * 32 + 4) == 2, "ddd size unchanged at 2 sectors");

    // aaa: the game reads the patched size (1 sector = 2048 B), all from
    // the replacement file.
    n = arc->read(fd, SynthArchive::kAaa, buf.data(), 2048);
    check(n == 2048 && all_eq(buf.data(), 2048, 0xE3), "aaa read returns the replacement file");
    // A stale read at the ORIGINAL size (5 sectors) returns the replacement
    // for the effective range, then the original archive bytes past it:
    // those bytes are outside every entry's range now, so they are served
    // as-is. The game never does this (it uses the patched directory size).
    n = arc->read(fd, SynthArchive::kAaa, buf.data(), 5 * 2048);
    check(n == 5 * 2048, "aaa stale-size read returns full 5 sectors");
    check(all_eq(buf.data(), 2048, 0xE3), "aaa stale-size read: first sector is the replacement");
    check(all_eq(buf.data() + 2048, 4 * 2048, 0xA0),
          "aaa stale-size read: past the effective range is the original archive data");

    // bbb: replacement 7000 B (larger than original 6144 B), then padding.
    n = arc->read(fd, SynthArchive::kBbb, buf.data(), 4 * 2048);
    check(n == 4 * 2048, "bbb read returns full 4 sectors");
    check(all_eq(buf.data(), 7000, 0xE1), "bbb first 7000 B come from zeta's file (not alpha's)");
    check(all_eq(buf.data() + 7000, 4 * 2048 - 7000, 0), "bbb tail is zero padding");

    // ccc: replacement 1000 B, then padding to 1 sector.
    n = arc->read(fd, SynthArchive::kCcc, buf.data(), 2048);
    check(n == 2048, "ccc read returns 1 sector");
    check(all_eq(buf.data(), 1000, 0xE2), "ccc first 1000 B come from the replacement file");
    check(all_eq(buf.data() + 1000, 1048, 0), "ccc tail is zero padding");

    // ddd: untouched, archive bytes.
    n = arc->read(fd, SynthArchive::kDdd, buf.data(), 2 * 2048);
    check(n == 2 * 2048 && all_eq(buf.data(), 2 * 2048, 0xD0), "ddd read returns archive bytes");

    // Cross-entry read: last 100 B of aaa's replacement + the gap (original
    // aaa data, now outside every entry) + first 200 B of bbb's replacement.
    // aaa's effective range ends at 4096; bbb starts at 12288.
    n = arc->read(fd, SynthArchive::kAaa + 2048 - 100, buf.data(), 100 + 8192 + 200);
    check(n == 100 + 8192 + 200, "cross-entry read returns 8492 bytes");
    check(all_eq(buf.data(), 100, 0xE3), "cross-entry: aaa replacement tail");
    check(all_eq(buf.data() + 100, 8192, 0xA0), "cross-entry: gap holds the original aaa data");
    check(all_eq(buf.data() + 100 + 8192, 200, 0xE1), "cross-entry: bbb replacement follows");

    // Read spanning directory -> gap -> aaa.
    n = arc->read(fd, 0, buf.data(), 2048);
    check(n == 2048, "directory+gap read returns 2048 bytes");
    check(read_u32le(buf.data() + 8 + 1 * 32 + 4) == 4,
          "directory+gap read has patched bbb size");
    check(all_eq(buf.data() + 136, 2048 - 136, 0), "gap between directory and data is zero");

    // EOF behaviour.
    n = arc->read(fd, SynthArchive::kFileSize, buf.data(), 100);
    check(n == 0, "read at EOF returns 0");
    n = arc->read(fd, SynthArchive::kFileSize - 10, buf.data(), 100);
    check(n == 10 && all_eq(buf.data(), 10, 0xD0), "partial read at EOF returns 10 bytes");

    // patch() (MapViewOfFile path): buffer pre-filled from the archive.
    std::vector<uint8_t> view(4 * 2048, 0xB0);
    arc->patch(view.data(), SynthArchive::kBbb, 4 * 2048);
    check(all_eq(view.data(), 7000, 0xE1) && all_eq(view.data() + 7000, 4 * 2048 - 7000, 0),
          "patch() replaces bbb region in a mapped view");
    std::vector<uint8_t> dirview(136, 0);
    ::pread(fd, dirview.data(), dirview.size(), 0);
    arc->patch(dirview.data(), 0, 136);
    check(read_u32le(dirview.data() + 8 + 1 * 32 + 4) == 4, "patch() fixes bbb size in a mapped directory");

    ::close(fd);
    return 0;
}

int test_real_header(const std::string& path) {
    FakeProvider provider; // empty root: no replacements
    provider.root = "/nonexistent";
    auto arc = ImgArchive::open(path, "gta3.img", "gta3.img", provider);
    check(arc != nullptr, "real gta3.img header parses as VER2");
    if (!arc) return 1;
    check(arc->entry_count() == 16316, "real gta3.img has 16,316 entries");
    check(arc->replaced_count() == 0, "real gta3.img: 0 replaced with empty provider");
    check(arc->file_size() == 1048576, "header dump file size is 1 MiB");

    // Spot-check directory entries against the values proven from the
    // laptop's gta3.img (imgcheck2.ps1, 2026-12-11): entry name, offset and
    // size in sectors, via a directory read.
    std::vector<uint8_t> dir(8 + 32 * 16316);
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    ssize_t n = arc->read(fd, 0, dir.data(), static_cast<uint32_t>(dir.size()));
    ::close(fd);
    check(n == static_cast<ssize_t>(dir.size()), "real directory read returns full directory");
    auto find = [&](const char* name) -> const uint8_t* {
        for (uint32_t i = 0; i < 16316; ++i) {
            const uint8_t* e = dir.data() + 8 + 32 * i;
            char nm[25] = {};
            std::memcpy(nm, e + 8, 24);
            if (std::strcmp(nm, name) == 0) return e;
        }
        return nullptr;
    };
    const uint8_t* e = find("laepetrol1a.dff");
    check(e && read_u32le(e) == 391510 && read_u32le(e + 4) == 32, "laepetrol1a.dff off 391510 size 32");
    e = find("barrio1_lae.txd");
    check(e && read_u32le(e) == 392811 && read_u32le(e + 4) == 268, "barrio1_lae.txd off 392811 size 268");
    e = find("lae_4.col");
    check(e && read_u32le(e) == 400104 && read_u32le(e + 4) == 38, "lae_4.col off 400104 size 38");
    e = find("bfori.dff");
    check(e != nullptr, "bfori.dff present (DYOM target)");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    auto tmp = std::filesystem::temp_directory_path() /
               ("img_archive_test_" + std::to_string(static_cast<long long>(::getpid())));
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp);
    test_synth(tmp);
    if (argc > 1) {
        test_real_header(argv[1]);
    } else {
        std::fprintf(stderr, "note: pass a real .img header dump as argv[1] to also check it\n");
    }
    std::filesystem::remove_all(tmp);
    if (failures == 0) {
        std::fprintf(stderr, "ALL CHECKS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d CHECK(S) FAILED\n", failures);
    return 1;
}
