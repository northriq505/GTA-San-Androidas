#include "paths.hpp"

#include "process.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ma::host::win32 {

namespace {

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> split(std::string_view path) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : path) {
        if (c == '\\') {
            if (!current.empty()) {
                parts.push_back(current);
            }
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

std::optional<std::string_view> strip_root(std::string_view path, std::string_view root) {
    if (path.size() < root.size() || !iequals(path.substr(0, root.size()), root)) {
        return std::nullopt;
    }
    std::string_view rest = path.substr(root.size());
    if (!rest.empty() && rest.front() != '\\') {
        return std::nullopt;
    }
    while (!rest.empty() && rest.front() == '\\') {
        rest.remove_prefix(1);
    }
    return rest;
}

// ---- ModLoader v1 (loose-file overrides only) ----
// Mods live in <app files>/modloader/ (game_dir.parent_path() / "modloader"),
// NOT inside files/game, so they never pollute the verified game-data tree.
// Layout mirrors the game tree: modloader/<mod-name>/data/handling.cfg etc.
// Mod folders are scanned ONCE (sorted alphabetically, case-insensitive);
// if two mods replace the same file, the alphabetically LATER one wins.
// New mods / new mod folders require a game restart (the scan + the
// per-path override cache below are only built once per process).
// v1 limits (see build-status.md): only regular files are overridden, so
// directory listings (FindFirstFile) still enumerate files/game only, and
// files packed inside .img archives (gta3.img etc.) are NOT replaced —
// that needs the V2 .img-entry redirect. .asi/.dll/.cs are not supported.
std::string to_forward_slashes(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c == '\\') {
            c = '/';
        }
    }
    return out;
}

std::optional<std::filesystem::path> modloader_override(std::string_view relative) {
    // Cache per relative guest path (hit or miss): the mod list is fixed for
    // the lifetime of the process (restart required for new mods), so a
    // cached miss stays correct. This also keeps hot paths cheap — the game
    // re-opens its audio stream files dozens of times per second.
    static std::mutex cache_mutex;
    static std::unordered_map<std::string, std::optional<std::filesystem::path>> cache;
    const std::string key(relative);
    {
        std::lock_guard lock(cache_mutex);
        if (auto it = cache.find(key); it != cache.end()) {
            return it->second;
        }
    }
    std::optional<std::filesystem::path> found;
    // Later alphabet wins: scan in reverse sorted order, first hit wins.
    const auto& dirs = mod_directories();
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
        auto candidate = resolve_case(*it, relative);
        std::error_code ec;
        if (candidate && std::filesystem::is_regular_file(*candidate, ec)) {
            found = candidate;
            break;
        }
    }
    {
        std::lock_guard lock(cache_mutex);
        cache.emplace(key, found);
    }
    if (found) {
        // Log once per distinct overridden file (never flood the log for
        // files the game re-opens constantly, e.g. audio streams).
        static std::mutex log_mutex;
        static std::unordered_set<std::string> logged;
        std::lock_guard lock(log_mutex);
        if (logged.insert(key).second) {
            std::string mod_rel = to_forward_slashes(found->lexically_relative(modloader_root()).string());
            std::fprintf(stderr, "[MOD] override \"%s\" -> \"modloader/%s\"\n",
                         to_forward_slashes(relative).c_str(), mod_rel.c_str());
        }
    }
    return found;
}

}

std::filesystem::path modloader_root() { return process().game_dir.parent_path() / "modloader"; }

// CLEO scripts live in <app files>/cleo/ (game_dir.parent_path() / "cleo"),
// beside modloader/ — NOT inside files/game, so they never pollute the
// verified game-data tree. One .cs file = one script thread; new scripts
// require a game restart (the scan runs once per process).
std::filesystem::path cleo_root() { return process().game_dir.parent_path() / "cleo"; }

const std::vector<std::filesystem::path>& mod_directories() {
    static std::vector<std::filesystem::path> dirs;
    static std::once_flag once;
    std::call_once(once, [] {
        std::error_code ec;
        if (!std::filesystem::is_directory(modloader_root(), ec)) {
            return;
        }
        for (std::filesystem::directory_iterator it(modloader_root(), ec), end; !ec && it != end;
             it.increment(ec)) {
            if (it->is_directory(ec)) {
                dirs.push_back(it->path());
            }
        }
        std::sort(dirs.begin(), dirs.end(), [](const std::filesystem::path& a, const std::filesystem::path& b) {
            std::string an = a.filename().string();
            std::string bn = b.filename().string();
            for (char& c : an) c = lower(c);
            for (char& c : bn) c = lower(c);
            if (an != bn) {
                return an < bn;
            }
            return a.filename().string() < b.filename().string();
        });
    });
    return dirs;
}

std::string normalize_guest_path(std::string_view path, std::string_view cwd) {
    std::string p(path);
    for (char& c : p) {
        if (c == '/') {
            c = '\\';
        }
    }
    std::string absolute;
    if (p.size() >= 2 && p[1] == ':') {
        absolute = p;
    } else if (!p.empty() && p[0] == '\\') {
        absolute = std::string(cwd.substr(0, 2)) + p;
    } else {
        absolute = std::string(cwd) + "\\" + p;
    }
    std::string drive = absolute.substr(0, 2);
    drive[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(drive[0])));
    std::vector<std::string> out;
    for (auto& part : split(std::string_view(absolute).substr(2))) {
        if (part == ".") {
            continue;
        }
        if (part == "..") {
            if (!out.empty()) {
                out.pop_back();
            }
            continue;
        }
        while (!part.empty() && (part.back() == ' ' || part.back() == '.')) {
            part.pop_back();
        }
        if (!part.empty()) {
            out.push_back(part);
        }
    }
    std::string result = drive + "\\";
    for (size_t i = 0; i < out.size(); ++i) {
        if (i != 0) {
            result += '\\';
        }
        result += out[i];
    }
    return result;
}

namespace {

std::optional<std::filesystem::path> resolve_case_uncached(const std::filesystem::path& base, std::string_view relative) {
    std::filesystem::path current = base;
    auto parts = split(relative);
    for (size_t i = 0; i < parts.size(); ++i) {
        std::filesystem::path exact = current / parts[i];
        std::error_code ec;
        if (std::filesystem::exists(exact, ec)) {
            current = exact;
            continue;
        }
        bool found = false;
        for (std::filesystem::directory_iterator it(current, ec), end; !ec && it != end; it.increment(ec)) {
            if (iequals(it->path().filename().string(), parts[i])) {
                current = it->path();
                found = true;
                break;
            }
        }
        if (!found) {
            if (i + 1 != parts.size()) {
                return std::nullopt;
            }
            current = exact;
        }
    }
    return current;
}

}  // namespace

std::optional<std::filesystem::path> resolve_case(const std::filesystem::path& base, std::string_view relative) {
    // On case-sensitive filesystems (Android f2fs/ext4) a miss scans the whole
    // directory. GTA SA opens its audio stream files dozens of times per
    // second, so cache successful resolutions. Negative results are NOT cached
    // so that save files created later are still found.
    static std::mutex cache_mutex;
    static std::unordered_map<std::string, std::filesystem::path> cache;
    const std::string key = base.string() + "|" + std::string(relative);
    {
        std::lock_guard lock(cache_mutex);
        if (auto it = cache.find(key); it != cache.end()) {
            return it->second;
        }
    }
    auto result = resolve_case_uncached(base, relative);
    if (result) {
        std::lock_guard lock(cache_mutex);
        cache.emplace(key, *result);
    }
    return result;
}

namespace {

std::mutex g_cwd_mutex;
std::string g_cwd(kGuestGameRoot);

}

std::string current_directory() {
    std::lock_guard lock(g_cwd_mutex);
    return g_cwd;
}

void set_current_directory(std::string guest_path) {
    std::lock_guard lock(g_cwd_mutex);
    g_cwd = std::move(guest_path);
}

std::optional<std::filesystem::path> host_path_for(std::string_view guest_path) {
    std::string normalized = normalize_guest_path(guest_path, current_directory());
    if (auto rest = strip_root(normalized, kGuestGameRoot)) {
        // ModLoader v1: a loose file in files/modloader/<mod>/... wins over
        // the same path under files/game. Documents paths are untouched.
        if (auto mod = modloader_override(*rest)) {
            return mod;
        }
        return resolve_case(process().game_dir, *rest);
    }
    if (auto rest = strip_root(normalized, kGuestDocuments)) {
        return resolve_case(process().user_dir / "Documents", *rest);
    }
    return std::nullopt;
}

bool wildcard_match(std::string_view pattern, std::string_view name) {
    if (pattern == "*.*" || pattern == "*") {
        return true;
    }
    size_t p = 0;
    size_t n = 0;
    size_t star = std::string_view::npos;
    size_t mark = 0;
    while (n < name.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || lower(pattern[p]) == lower(name[n]))) {
            ++p;
            ++n;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = n;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && (pattern[p] == '*' || pattern[p] == '.')) {
        ++p;
    }
    return p == pattern.size();
}

}
