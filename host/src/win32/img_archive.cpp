// ModLoader V2: replace entries inside GTA SA .img archives (VER2).
// See img_archive.hpp for the design. Logging uses fprintf(stderr) like the
// rest of the win32 layer (it lands in logcat as [MOD-IMG] lines).

#include "img_archive.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ma::host::win32 {

namespace {

constexpr uint64_t kSector = 2048;
constexpr uint32_t kMaxEntries = 1000000;

uint32_t read_u32le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void write_u32le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

std::string lower_str(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

uint32_t sectors_for(uint64_t bytes) {
    if (bytes == 0) {
        return 0;
    }
    uint64_t s = (bytes + kSector - 1) / kSector;
    return s > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(s);
}

} // namespace

uint32_t ImgArchive::Entry::effective_sectors() const {
    if (replaced()) {
        uint32_t s = sectors_for(repl_size);
        return s == 0 ? size_sectors : s;
    }
    return size_sectors;
}

std::shared_ptr<ImgArchive> ImgArchive::open(const std::filesystem::path& host_path,
                                             const std::string& archive_lower,
                                             const std::string& guest_name,
                                             ImgModProvider& provider) {
    int fd = ::open(host_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return nullptr;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        return nullptr;
    }
    uint64_t file_size = static_cast<uint64_t>(st.st_size);

    uint8_t header[8];
    if (::pread(fd, header, sizeof(header), 0) != static_cast<ssize_t>(sizeof(header)) ||
        std::memcmp(header, "VER2", 4) != 0) {
        ::close(fd);
        return nullptr; // not a VER2 archive (v1, or not an archive at all)
    }
    uint32_t count = read_u32le(header + 4);
    uint64_t dir_size = 8ull + 32ull * count;
    if (count == 0 || count > kMaxEntries || dir_size > file_size) {
        std::fprintf(stderr, "[MOD-IMG] \"%s\": bad VER2 directory (count=%u, file=%llu B)\n",
                     guest_name.c_str(), count, static_cast<unsigned long long>(file_size));
        ::close(fd);
        return nullptr;
    }

    std::vector<uint8_t> raw_dir(static_cast<size_t>(dir_size));
    if (::pread(fd, raw_dir.data(), raw_dir.size(), 0) != static_cast<ssize_t>(raw_dir.size())) {
        ::close(fd);
        return nullptr;
    }
    ::close(fd);

    auto arc = std::shared_ptr<ImgArchive>(new ImgArchive());
    arc->archive_lower_ = archive_lower;
    arc->guest_name_ = guest_name;
    arc->file_size_ = file_size;
    arc->dir_size_ = dir_size;
    arc->patched_dir_ = raw_dir;

    arc->entries_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = raw_dir.data() + 8 + 32ull * i;
        Entry entry;
        entry.offset_sectors = read_u32le(e);
        entry.size_sectors = read_u32le(e + 4);
        // Name field is 24 bytes, null-terminated, with non-zero garbage
        // after the NUL (proven from the real gta3.img header).
        const char* name = reinterpret_cast<const char*>(e + 8);
        size_t len = 0;
        while (len < 24 && name[len] != '\0') {
            ++len;
        }
        entry.name.assign(name, len);
        entry.lower_name = lower_str(entry.name);
        arc->entries_.push_back(std::move(entry));
    }
    arc->by_offset_.reserve(count);
    for (const auto& e : arc->entries_) {
        arc->by_offset_.push_back(&e);
    }
    std::sort(arc->by_offset_.begin(), arc->by_offset_.end(),
              [](const Entry* a, const Entry* b) { return a->byte_offset() < b->byte_offset(); });

    // Resolve replacements: one scan of the mod folders per archive (the
    // provider returns mods in alphabetical order; a later mod's file for
    // the same entry overwrites an earlier one in the map).
    std::vector<ImgModFile> provided = provider.list(archive_lower);
    std::unordered_map<std::string, const ImgModFile*> by_entry;
    by_entry.reserve(provided.size());
    for (const auto& f : provided) {
        by_entry[lower_str(f.entry_name)] = &f;
    }
    for (uint32_t i = 0; i < count; ++i) {
        Entry& entry = arc->entries_[i];
        auto it = by_entry.find(entry.lower_name);
        if (it == by_entry.end() || it->second->size == 0) {
            continue;
        }
        int rfd = ::open(it->second->path.c_str(), O_RDONLY | O_CLOEXEC);
        if (rfd < 0) {
            std::fprintf(stderr, "[MOD-IMG] \"%s\": cannot open replacement \"%s\" (%s)\n",
                         guest_name.c_str(), it->second->path.c_str(), std::strerror(errno));
            continue;
        }
        entry.repl_path = it->second->path;
        entry.repl_mod = it->second->mod_name;
        entry.repl_size = it->second->size;
        entry.repl_fd = rfd;
        // Patch the directory size field for this entry to the replacement
        // size (in sectors), so the game requests the full replacement
        // instead of the original sector count.
        write_u32le(arc->patched_dir_.data() + 8 + 32ull * i + 4, entry.effective_sectors());
        ++arc->replaced_count_;
        std::fprintf(stderr, "[MOD-IMG] \"%s\": \"%s\" %llu B (was %llu B) <- modloader/%s/%s/%s\n",
                     guest_name.c_str(), entry.name.c_str(),
                     static_cast<unsigned long long>(entry.repl_size),
                     static_cast<unsigned long long>(static_cast<uint64_t>(entry.size_sectors) * kSector),
                     entry.repl_mod.c_str(), archive_lower.c_str(), it->second->entry_name.c_str());
    }
    // Mod files with no matching directory entry cannot be added in V2
    // (inserting one would move the data start and invalidate every stored
    // offset). Log them once so the mod author knows.
    for (const auto& f : provided) {
        std::string lower = lower_str(f.entry_name);
        bool found = false;
        for (const auto& e : arc->entries_) {
            if (e.lower_name == lower) {
                found = true;
                break;
            }
        }
        if (!found) {
            std::fprintf(stderr,
                         "[MOD-IMG] \"%s\": \"%s\" in modloader/%s/%s/ has no entry in the archive, "
                         "skipped (new entries not supported in V2)\n",
                         guest_name.c_str(), f.entry_name.c_str(), f.mod_name.c_str(), archive_lower.c_str());
        }
    }
    if (arc->replaced_count_ > 0) {
        std::fprintf(stderr, "[MOD-IMG] \"%s\": %zu entries, %zu replaced\n", guest_name.c_str(),
                     arc->entries_.size(), arc->replaced_count_);
    }
    return arc;
}

ImgArchive::~ImgArchive() {
    for (auto& e : entries_) {
        if (e.repl_fd >= 0) {
            ::close(e.repl_fd);
            e.repl_fd = -1;
        }
    }
}

template <typename F>
void ImgArchive::walk(uint64_t offset, uint32_t size, F&& visit) const {
    uint64_t cur = offset;
    uint64_t end = offset + size;
    uint32_t out = 0;
    // The entry governing the current position. A read is sticky to the
    // entry it started in until that entry's effective range ends: a grown
    // replacement's range overlaps the following entries' ranges, so
    // re-resolving mid-read would wrongly switch to the next entry (its
    // offset falls inside the grown range) and serve that entry's data as
    // the first entry's zero padding.
    const Entry* current = nullptr;
    uint64_t current_end = 0;
    while (cur < end) {
        if (cur < dir_size_) {
            // Archive directory (header + entries): serve patched bytes.
            uint64_t n = std::min<uint64_t>(end, dir_size_) - cur;
            if (!visit(SegKind::kPatchedDir, nullptr, cur, out, static_cast<uint32_t>(n))) {
                return;
            }
            cur += n;
            out += static_cast<uint32_t>(n);
            current = nullptr;
            current_end = 0;
            continue;
        }
        if (current == nullptr || cur >= current_end) {
            // (Re)resolve the entry covering cur: the last entry whose
            // byte offset is <= cur and whose effective range contains cur.
            current = nullptr;
            auto it = std::upper_bound(by_offset_.begin(), by_offset_.end(), cur,
                                       [](uint64_t value, const Entry* e) {
                                           return value < e->byte_offset();
                                       });
            if (it != by_offset_.begin()) {
                const Entry* cand = *(it - 1);
                if (cur < cand->byte_offset() + cand->effective_bytes()) {
                    current = cand;
                    current_end = cand->byte_offset() + cand->effective_bytes();
                }
            }
            if (current == nullptr) {
                // Gap between entries, or past the last entry: archive bytes
                // up to the next entry start or the archive's EOF.
                uint64_t next_start = file_size_;
                if (it != by_offset_.end()) {
                    next_start = std::min(next_start, (*it)->byte_offset());
                }
                if (cur >= next_start) {
                    return; // EOF: nothing more to serve.
                }
                uint64_t n = std::min(end, next_start) - cur;
                if (!visit(SegKind::kArchive, nullptr, cur, out, static_cast<uint32_t>(n))) {
                    return;
                }
                cur += n;
                out += static_cast<uint32_t>(n);
                continue;
            }
        }
        // Serve [cur, min(end, current_end)) from the governing entry.
        uint64_t seg_end = std::min(end, current_end);
        uint64_t n = seg_end - cur;
        if (current->replaced()) {
            uint64_t repl_off = cur - current->byte_offset();
            if (repl_off < current->repl_size) {
                // Part of the replacement file itself.
                uint64_t m = std::min<uint64_t>(n, current->repl_size - repl_off);
                if (!visit(SegKind::kReplacement, current, repl_off, out, static_cast<uint32_t>(m))) {
                    return;
                }
                cur += m;
                out += static_cast<uint32_t>(m);
                continue; // remainder (if any) is the last sector's padding
            }
            // Past the replacement's end, inside its last sector.
            if (!visit(SegKind::kZero, current, 0, out, static_cast<uint32_t>(n))) {
                return;
            }
        } else {
            if (!visit(SegKind::kArchive, current, cur, out, static_cast<uint32_t>(n))) {
                return;
            }
        }
        cur += n;
        out += static_cast<uint32_t>(n);
    }
}

ssize_t ImgArchive::read(int archive_fd, uint64_t offset, void* dst, uint32_t size) const {
    uint8_t* out = static_cast<uint8_t*>(dst);
    uint32_t done = 0;
    bool failed = false;
    walk(offset, size, [&](SegKind kind, const Entry* entry, uint64_t src_off, uint32_t dst_off,
                           uint32_t len) {
        if (failed) {
            return false;
        }
        switch (kind) {
        case SegKind::kArchive: {
            ssize_t n = ::pread(archive_fd, out + dst_off, len, static_cast<off_t>(src_off));
            if (n < 0) {
                failed = true;
                return false;
            }
            if (static_cast<uint32_t>(n) < len) {
                // Short read (should not happen inside the file): zero-fill
                // the rest and stop, as if at EOF.
                std::memset(out + dst_off + n, 0, len - static_cast<uint32_t>(n));
                done += static_cast<uint32_t>(n);
                failed = true;
                return false;
            }
            break;
        }
        case SegKind::kPatchedDir:
            std::memcpy(out + dst_off, patched_dir_.data() + src_off, len);
            break;
        case SegKind::kReplacement: {
            ssize_t n = ::pread(entry->repl_fd, out + dst_off, len, static_cast<off_t>(src_off));
            if (n < 0) {
                failed = true;
                return false;
            }
            if (static_cast<uint32_t>(n) < len) {
                std::memset(out + dst_off + n, 0, len - static_cast<uint32_t>(n));
            }
            break;
        }
        case SegKind::kZero:
            std::memset(out + dst_off, 0, len);
            break;
        }
        done += len;
        return true;
    });
    if (failed && done == 0) {
        return -1;
    }
    return static_cast<ssize_t>(done);
}

void ImgArchive::patch(void* dst, uint64_t offset, uint32_t size) const {
    uint8_t* out = static_cast<uint8_t*>(dst);
    walk(offset, size, [&](SegKind kind, const Entry* entry, uint64_t src_off, uint32_t dst_off,
                           uint32_t len) {
        switch (kind) {
        case SegKind::kArchive:
            break; // buffer already holds the archive's bytes there
        case SegKind::kPatchedDir:
            std::memcpy(out + dst_off, patched_dir_.data() + src_off, len);
            break;
        case SegKind::kReplacement: {
            ssize_t n = ::pread(entry->repl_fd, out + dst_off, len, static_cast<off_t>(src_off));
            if (n < 0) {
                std::memset(out + dst_off, 0, len);
            } else if (static_cast<uint32_t>(n) < len) {
                std::memset(out + dst_off + n, 0, len - static_cast<uint32_t>(n));
            }
            break;
        }
        case SegKind::kZero:
            std::memset(out + dst_off, 0, len);
            break;
        }
        return true;
    });
}

} // namespace ma::host::win32
