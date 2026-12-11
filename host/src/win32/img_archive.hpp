#pragma once

// ModLoader V2: replace entries inside GTA SA .img archives (VER2).
//
// The game reads models/textures/collision/animation out of archives such as
// models/gta3.img through CdStream (overlapped ReadFile at sector offsets)
// and, for the archive directory, through plain ReadFile / MapViewOfFile.
// A mod replaces an entry by shipping a loose file at
//   modloader/<mod-name>/<archive>.img/<entry-name>
// e.g. modloader/spbu-peta/gta3.img/laepetrol1a.dff
// (same mod scan order as ModLoader v1: alphabetically later mod wins,
// case-insensitive, restart required for new mods).
//
// Two things make a plain byte-range redirect insufficient, so this module
// does both:
//   1. Directory patching: when the game reads the archive directory, the
//      size field of each replaced entry is rewritten to the replacement
//      file's size (in sectors). Replacements are usually much LARGER than
//      the originals (barrio1_lae.txd 3.5 MB vs 549 KB, laepetrol1a.dff
//      2.8 MB vs 65 KB), so without this the game would request the original
//      sector count and truncate the replacement mid-file.
//   2. Data redirect: reads landing inside a replaced entry's (new) range
//      are served from the replacement file; bytes past the replacement's
//      end inside its last sector are zero-filled; everything else comes
//      from the archive unchanged.
//
// New entries (a mod file whose name is NOT in the archive directory, e.g.
// shalat.ifp, Madara.dff) are NOT supported: adding one would move the data
// start and invalidate every stored offset. They are logged once and skipped.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ma::host::win32 {

// One file a mod provides for an .img archive.
struct ImgModFile {
    std::string mod_name;   // mod folder name, e.g. "spbu-peta"
    std::string entry_name; // file name as on disk, e.g. "laepetrol1a.dff"
    std::filesystem::path path;
    uint64_t size = 0;
};

// Source of mod-provided .img entries. Implemented in files.cpp on top of
// the ModLoader v1 mod scan. list() must return files in mod order
// (alphabetical); when two mods provide the same entry, the later one in
// the returned list wins.
struct ImgModProvider {
    virtual ~ImgModProvider() = default;
    virtual std::vector<ImgModFile> list(const std::string& archive_lower) = 0;
};

class ImgArchive {
public:
    // Parse the VER2 .img at host_path. Returns nullptr when the file is not
    // a VER2 archive (or cannot be read). `archive_lower` is the archive
    // file name lowercased, e.g. "gta3.img". `guest_name` is only used for
    // log lines.
    static std::shared_ptr<ImgArchive> open(const std::filesystem::path& host_path,
                                            const std::string& archive_lower,
                                            const std::string& guest_name,
                                            ImgModProvider& provider);

    ~ImgArchive();

    const std::string& archive_name() const { return archive_lower_; }
    size_t entry_count() const { return entries_.size(); }
    size_t replaced_count() const { return replaced_count_; }
    uint64_t file_size() const { return file_size_; }

    // Fill dst[0..size) for a read at byte `offset` in the archive: directory
    // bytes (with patched sizes), replaced entries (from the mod files) and
    // everything else from archive_fd. Returns bytes filled, or -1 on a read
    // error; stops at the archive's EOF (returns fewer bytes).
    ssize_t read(int archive_fd, uint64_t offset, void* dst, uint32_t size) const;

    // Overwrite only the directory / replaced-entry / padding segments of a
    // buffer that was already filled from the archive (MapViewOfFile path).
    void patch(void* dst, uint64_t offset, uint32_t size) const;

private:
    struct Entry {
        std::string name;       // as in the directory (original case)
        std::string lower_name; // lowercased, for lookup
        uint32_t offset_sectors = 0;
        uint32_t size_sectors = 0; // original size from the directory
        std::filesystem::path repl_path;
        std::string repl_mod;
        uint64_t repl_size = 0;
        int repl_fd = -1; // open for the archive's lifetime, -1 when none
        uint32_t effective_sectors() const;
        uint64_t byte_offset() const { return static_cast<uint64_t>(offset_sectors) * 2048ull; }
        uint64_t effective_bytes() const {
            return static_cast<uint64_t>(effective_sectors()) * 2048ull;
        }
        bool replaced() const { return repl_fd >= 0; }
    };

    std::string archive_lower_;
    std::string guest_name_;
    uint64_t file_size_ = 0;
    std::vector<Entry> entries_;            // directory order
    std::vector<const Entry*> by_offset_;   // entries sorted by byte_offset
    std::vector<uint8_t> patched_dir_;      // [0, dir_size): header + directory, sizes patched
    uint64_t dir_size_ = 0;
    size_t replaced_count_ = 0;

    enum class SegKind { kArchive, kPatchedDir, kReplacement, kZero };
    struct Seg {
        SegKind kind;
        const Entry* entry; // only for kReplacement
        uint64_t src_off;   // archive offset / patched-dir offset / replacement offset
        uint32_t dst_off;
        uint32_t len;
    };
    // Split [offset, offset+size) into segments; `visit` is called per
    // segment (return false to stop early). No allocation on the hot path.
    template <typename F>
    void walk(uint64_t offset, uint32_t size, F&& visit) const;
};

} // namespace ma::host::win32
