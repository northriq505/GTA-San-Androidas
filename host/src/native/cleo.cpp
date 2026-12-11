// CLEO runtime, Tahap 1 (2026-12-11).
//
// Runs PC CLEO .cs scripts (SCM bytecode) inside GTA San Androidas.
// Test script: jamaah.cs (SPBU + Sholat, 910 B, 86 instructions, fully
// disassembled in cleo-tahap1/jamaah.asm). The visible Tahap 1 proof is the
// 5 peds spawning at the right positions/models/headings when J+M is pressed.
//
// Bytecode model (verified against openrw + GTAMods SCM language + jamaah.cs
// and main.scm, see cleo-tahap1/):
//  - instruction = uint16 opcode (little-endian) + operands. Bit 15 of the
//    opcode word = NOT: a negated condition opcode inverts its result.
//  - operand types (GTAMods Wiki): 00 EOAL (0 B), 01 i32 (4 B), 02 global
//    var (2 B index), 03 local var (2 B index), 04 i8 (1 B), 05 i16 (2 B),
//    06 f32 (4 B), 07/08 array (6 B), 09 string8 (8 B), 0A/0B string var
//    (2 B), 0C/0D string array (6 B), 0E var-length string (1 B len + bytes),
//    0F 16 B, 10/11 2 B, 12/13 6 B.
//  - jumps (0002/004C/004D/0050): label < 0 -> target byte offset = -label
//    (baseAddress = 0 for .cs files); label >= 0 -> absolute byte offset.
//    Verified: jamaah GOTO@33 arg -40 -> 40, GOTO@121 arg -128 -> 128.
//  - IF (00D6) flag: 0 = single condition, 1..8 = AND (count = v+1),
//    21..28 = OR (count = v-19). The next `count` opcodes are conditions;
//    their boolean results are accumulated, then 004C/004D branches on it.
//  - locals 32/33 are TIMERA/TIMERB: auto-incremented by game milliseconds
//    every tick (Sanny Builder convention; jamaah uses local 33 as a 31 s
//    timeout and never increments it in code).
//  - globals: host-side array (2048 int32). Global 8 = $PLAYER_CHAR =
//    player index 0; global 12 = $PLAYER_ACTOR = player ped pointer.
//  - wait (0001): deadline in CTimer milliseconds (0x00B7CB84); wait 0 =
//    resume next frame. A thread executes at most kMaxInstrPerFrame
//    instructions per frame, so a wait-less loop can never freeze the game.
//
// Opcode policy: supported opcodes are executed; known-but-unimplemented
// opcodes (0605/0812 anim tasks, 0615/0618/061B/0687/070D/04EB — semantics
// still TBD) are logged once and skipped as no-ops; opcodes absent from
// kOpArgCounts terminate their thread with a log line (their length is
// unknowable, so blind skipping would desync the stream).
//
// Guest addresses are GTA SA PC 1.0 US, reused from coop.cpp (all verified
// lifted via functable.o). Do NOT restore Coop: this file shares only the
// proven spawn/guest-call patterns, no networking.

#include "cleo.hpp"

#include "../guest_memory.hpp"
#include "../input/input_state.hpp"
#include "../win32/paths.hpp"
#include "../win32/process.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ma::host::native {
namespace {

// ---------------------------------------------------------------------------
// Logging: [CLEO] -> stderr -> logcat tag SanAndroidas (same as [SP]/[MOD]).
// ---------------------------------------------------------------------------
void cleo_log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[CLEO] %s\n", buf);
}

// Log once per (opcode, thread) so a hot unsupported opcode cannot flood.
void cleo_log_once(const std::string& key, const char* fmt, ...) {
    static std::mutex mu;
    static std::unordered_set<std::string> seen;
    {
        std::lock_guard lock(mu);
        if (!seen.insert(key).second) return;
    }
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[CLEO] %s\n", buf);
}

// ---------------------------------------------------------------------------
// Guest addresses (GTA SA PC 1.0 US; from coop.cpp, verified lifted).
// ---------------------------------------------------------------------------
constexpr uint32_t kFindPlayerPed = 0x0056E210;         // cdecl (int) -> CPed*
constexpr uint32_t kWorldAdd = 0x00563220;              // cdecl (CEntity*)
constexpr uint32_t kWorldRemove = 0x00563280;           // cdecl (CEntity*)
constexpr uint32_t kPedOperatorNew = 0x005E4720;        // cdecl (uint size) -> void*
constexpr uint32_t kPedCtor = 0x005E8030;               // thiscall (CPed*, ePedType)
constexpr uint32_t kPedSetModelIndex = 0x005E4880;      // thiscall (CPed*, uint model)
constexpr uint32_t kStreamingRequestModel = 0x004087E0; // cdecl (int model, int flags)
constexpr uint32_t kStreamingLoadAll = 0x0040EA10;      // cdecl (bool onlyPriority)
constexpr uint32_t kPlaceableSetPosn = 0x00420B80;      // thiscall (CPlaceable*, x, y, z)
constexpr uint32_t kPlaceableSetHeading = 0x0043E0C0;   // thiscall (CPlaceable*, float)
constexpr uint32_t kTimerMs = 0x00B7CB84;               // CTimer::m_snTimeInMilliseconds

// CPed/CPhysical/CEntity field offsets (plugin-sdk; same anchors as coop.cpp).
constexpr uint32_t kPedMatrix = 0x14;        // CPlaceable::m_matrix (CMatrixLink*)
constexpr uint32_t kPedPlacementPos = 0x4;   // CPlaceable::m_placement.m_vPosn
constexpr uint32_t kEntFlags = 0x1C;         // CEntity flags; bit 10 = m_bStreamingDontDelete
constexpr uint32_t kPhysFlags = 0x44;        // CPhysical flags; 18-23 damage proofs
constexpr uint32_t kPedFlags = 0x46C;        // CPed::m_nPedFlags; bit 21 stay-in-place
constexpr uint32_t kPedCreatedBy = 0x484;    // CPed::m_nCreatedBy (2 = MISSION_CHAR)
constexpr uint32_t kPedHealth = 0x540;       // CPed::m_fHealth
constexpr uint32_t kPedVehicle = 0x58C;      // CPed::m_pVehicle
constexpr uint32_t kPedCurRot = 0x558;       // CPed::m_fCurrentRotation
constexpr uint32_t kPedSize = 0x79C;         // sizeof(CPed)
constexpr uint32_t kMatrixPos = 0x30;        // CMatrix::m_pos
constexpr uint32_t kCreatedByMission = 2;
constexpr int kStreamingGameRequired = 2;

// ---------------------------------------------------------------------------
// SCM operand decoding.
// ---------------------------------------------------------------------------
size_t arg_type_size(uint8_t t) {
    switch (t) {
    case 0x00: return 0;
    case 0x01: return 4;
    case 0x02: case 0x03: return 2;
    case 0x04: return 1;
    case 0x05: return 2;
    case 0x06: return 4;
    case 0x07: case 0x08: return 6;
    case 0x09: return 8;
    case 0x0A: case 0x0B: return 2;
    case 0x0C: case 0x0D: return 6;
    case 0x0E: return 0;  // var-length: 1 B len + bytes (handled separately)
    case 0x0F: return 16;
    case 0x10: case 0x11: return 2;
    case 0x12: case 0x13: return 6;
    default: return static_cast<size_t>(-1);  // unknown type
    }
}

struct Arg {
    uint8_t type = 0;
    int32_t i = 0;      // integer value (i8/i16/i32, or var index for 02/03)
    float f = 0.0f;     // float value (type 06)
    std::string s;      // string value (types 09/0E)
    bool is_var = false;       // type 02 (global) or 03 (local): a variable reference
    bool is_global = false;    // true = global var (02), false = local var (03)
    uint16_t var_index = 0;    // variable number for 02/03
};

struct Instr {
    size_t offset = 0;  // byte offset in the .cs file
    uint16_t op = 0;    // opcode without the NOT bit
    bool neg = false;   // bit 15 of the opcode word was set (NOT condition)
    std::vector<Arg> args;
};

// Opcode -> fixed argument count. Only opcodes listed here can be decoded;
// anything else terminates its thread (see header). Counts verified by the
// Python disassembler against jamaah.cs (86 instr, 0 errors) + main.scm +
// GTAMods List of opcodes / openrw. Variadic CLEO text opcodes (0AD1-0ADF)
// are NOT in this table: Tahap 1 has no script that needs them.
const std::map<uint16_t, int>& op_arg_counts() {
    static const std::map<uint16_t, int> k = {
        {0x0001, 1},  // wait
        {0x0002, 1},  // goto
        {0x0006, 2},  // set_lvar_int
        {0x000A, 2},  // add_lvar_int
        {0x0019, 2},  // is_gt (INTEGER — openrw: ScriptInt > ScriptInt)
        {0x004C, 1},  // goto_if_true
        {0x004D, 1},  // goto_if_false
        {0x004E, 0},  // terminate_this_script
        {0x0050, 1},  // gosub
        {0x0051, 0},  // return
        {0x009A, 6},  // create_char
        {0x00D6, 1},  // if
        {0x00DF, 1},  // is_char_in_any_car — condition
        {0x00E1, 2},  // is_button_pressed — condition
        {0x00FE, 8},  // locate_char_any_means_3d — condition
        {0x0110, 1},  // clear_wanted_level
        {0x0172, 2},  // get_char_heading
        {0x0173, 2},  // set_char_heading
        {0x01B9, 2},  // set_current_char_weapon (Tahap 1: log + no-op)
        {0x01C2, 1},  // mark_char_as_no_longer_needed
        {0x01F7, 2},  // set_police_ignore_player (Tahap 1: log + no-op)
        {0x0247, 1},  // request_model
        {0x0248, 1},  // has_model_loaded — condition
        {0x0256, 1},  // is_player_playing — condition
        {0x038B, 0},  // load_all_models_now
        {0x0395, 5},  // clear_area (Tahap 1: log + no-op)
        {0x03A4, 1},  // name_thread
        {0x03BF, 2},  // set_player_ignored_by_everyone (log + no-op)
        {0x04C4, 7},  // get_offset_from_char_in_world_coords
        {0x04EB, 2},  // unknown semantics (log + no-op)
        {0x04ED, 1},  // load_animation ("special actor" name; host-tracked)
        {0x04EE, 1},  // has_special_actor_loaded — condition (host-tracked)
        {0x04EF, 1},  // release_animation
        {0x0605, 9},  // task_play_anim (Tahap 1: log + no-op, Tahap 2: guest task)
        {0x0615, 1},  // unknown semantics (log + no-op)
        {0x0618, 2},  // unknown semantics (log + no-op)
        {0x061B, 1},  // unknown semantics (log + no-op)
        {0x0687, 1},  // unknown semantics (log + no-op)
        {0x070D, 1},  // unknown semantics (log + no-op)
        {0x0812, 9},  // perform_animation (Tahap 1: log + no-op, Tahap 2: guest task)
        {0x0AB0, 1},  // is_key_pressed — condition
    };
    return k;
}

// ---------------------------------------------------------------------------
// Script thread.
// ---------------------------------------------------------------------------
struct Thread {
    std::string name;                 // from 03A4, else the file name
    std::string file_name;
    std::vector<uint8_t> code;
    std::vector<Instr> instrs;        // pre-decoded, in file order
    std::unordered_map<size_t, size_t> offset_to_index;
    size_t pc = 0;                    // index into instrs
    std::array<int32_t, 40> locals{}; // 32/33 = TIMERA/TIMERB (auto-increment)
    std::vector<size_t> call_stack;   // gosub return indices
    uint32_t wait_until_ms = 0;       // 0 = not waiting
    bool waiting = false;
    bool terminated = false;
    // IF state: >0 while the next N opcodes are conditions.
    int cond_remaining = 0;
    bool cond_and = true;   // false = OR accumulation
    bool cond_mask = true;  // running accumulation (AND starts true, OR false)
    bool cond_result = false;
    // Peds this thread created (via 009A), for 01C2 removal + error cleanup.
    std::set<uint32_t> owned_peds;
    uint32_t last_timer_ms = 0;  // game ms at the previous tick (TIMERA/B)
};

struct CleoState {
    bool scanned = false;
    std::vector<Thread> threads;
    std::array<int32_t, 2048> globals{};
    std::unordered_set<int> models_loaded;    // model ids RequestModel+LoadAll'd
    std::unordered_set<std::string> anims_loaded;  // IFP names 04ED'd
};

CleoState& state() {
    static CleoState s;
    return s;
}

uint32_t game_ms() { return mem::read<uint32_t>(kTimerMs); }

// Decode one instruction at byte offset `off`. Returns false on any error
// (unknown opcode, bad arg type, overrun) with `err` set.
bool decode_one(const std::vector<uint8_t>& code, size_t off, Instr& out, std::string& err) {
    if (off + 2 > code.size()) {
        err = "truncated opcode";
        return false;
    }
    uint16_t raw = static_cast<uint16_t>(code[off] | (code[off + 1] << 8));
    out.offset = off;
    out.neg = (raw & 0x8000) != 0;
    out.op = raw & 0x7FFF;
    out.args.clear();
    auto it = op_arg_counts().find(out.op);
    if (it == op_arg_counts().end()) {
        char b[64];
        std::snprintf(b, sizeof(b), "unsupported opcode %04x", out.op);
        err = b;
        return false;
    }
    size_t p = off + 2;
    for (int a = 0; a < it->second; ++a) {
        if (p >= code.size()) {
            err = "truncated arguments";
            return false;
        }
        uint8_t t = code[p++];
        Arg arg;
        arg.type = t;
        if (t == 0x0E) {  // var-length string
            if (p >= code.size()) {
                err = "truncated string";
                return false;
            }
            uint8_t len = code[p++];
            if (p + len > code.size()) {
                err = "truncated string";
                return false;
            }
            arg.s.assign(reinterpret_cast<const char*>(code.data() + p), len);
            p += len;
        } else {
            size_t sz = arg_type_size(t);
            if (sz == static_cast<size_t>(-1) || p + sz > code.size()) {
                char b[64];
                std::snprintf(b, sizeof(b), "unknown arg type 0x%02x", t);
                err = b;
                return false;
            }
            const uint8_t* d = code.data() + p;
            switch (t) {
            case 0x01: arg.i = static_cast<int32_t>(d[0] | (d[1] << 8) | (d[2] << 16) | (d[3] << 24)); break;
            case 0x02: case 0x03:
                arg.is_var = true;
                arg.is_global = (t == 0x02);
                arg.var_index = static_cast<uint16_t>(d[0] | (d[1] << 8));
                arg.i = arg.var_index;
                break;
            case 0x04: arg.i = static_cast<int8_t>(d[0]); break;
            case 0x05: arg.i = static_cast<int16_t>(d[0] | (d[1] << 8)); break;
            case 0x06: {
                uint32_t bits = d[0] | (d[1] << 8) | (d[2] << 16) | (d[3] << 24);
                arg.f = std::bit_cast<float>(bits);
                arg.i = static_cast<int32_t>(bits);
                break;
            }
            case 0x09: arg.s.assign(reinterpret_cast<const char*>(d), 8); break;
            case 0x0A: case 0x0B: case 0x10: case 0x11:
                arg.i = static_cast<int16_t>(d[0] | (d[1] << 8));
                break;
            default:  // 07/08/0C/0D/0F/12/13: raw bytes, no value semantics in Tahap 1
                arg.i = 0;
                break;
            }
            p += sz;
        }
        out.args.push_back(std::move(arg));
    }
    return true;
}

// Pre-decode a whole .cs file. False = file unusable (logged by caller).
bool load_script(Thread& th, std::string& err) {
    size_t off = 0;
    while (off < th.code.size()) {
        Instr ins;
        if (!decode_one(th.code, off, ins, err)) {
            char b[160];
            std::snprintf(b, sizeof(b), "%s @%zu", err.c_str(), off);
            err = b;
            return false;
        }
        th.offset_to_index[off] = th.instrs.size();
        th.instrs.push_back(std::move(ins));
        // Advance: recompute the end from the decoded instruction. The next
        // opcode starts right after the last argument byte.
        // NOTE (bugfix 2026-12-11): every argument on disk is 1 type byte +
        // its data; the old walk forgot the type byte, so the very first
        // instruction (03A4 name_thread, string arg) landed 1 byte short
        // (offset 9) and decode failed with a bogus "unsupported opcode".
        const Instr& last = th.instrs.back();
        // Re-walk the raw bytes the same way decode_one did.
        size_t p = off + 2;
        for (const Arg& a : last.args) {
            if (a.type == 0x0E) {
                p += 2 + a.s.size();  // type + len + bytes
            } else {
                p += 1 + arg_type_size(a.type);  // type + data
            }
        }
        off = p;
    }
    return true;
}

std::string lower_ext(std::string_view s) {
    std::string out;
    for (char c : s) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

void scan_scripts() {
    CleoState& st = state();
    std::error_code ec;
    auto root = win32::cleo_root();
    if (!std::filesystem::is_directory(root, ec)) {
        cleo_log("no cleo/ folder at %s — no scripts loaded (create it and restart the game)",
                 root.string().c_str());
        return;
    }
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        if (lower_ext(it->path().extension().string()) != ".cs") continue;
        files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
        std::ifstream in(f, std::ios::binary);
        if (!in) {
            cleo_log("cannot open %s", f.filename().string().c_str());
            continue;
        }
        Thread th;
        th.file_name = f.filename().string();
        th.name = th.file_name;
        th.code.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        std::string err;
        if (!load_script(th, err)) {
            cleo_log("FAILED to decode %s: %s — script skipped", th.file_name.c_str(), err.c_str());
            continue;
        }
        th.last_timer_ms = game_ms();
        st.threads.push_back(std::move(th));
        cleo_log("loaded %s (%zu bytes, %zu instructions)",
                 st.threads.back().file_name.c_str(), st.threads.back().code.size(),
                 st.threads.back().instrs.size());
    }
    if (st.threads.empty()) {
        cleo_log("no scripts loaded (folder empty or all files failed to decode)");
    }
}

// ---------------------------------------------------------------------------
// Guest helpers.
// ---------------------------------------------------------------------------
uint32_t player_ped(GuestState& s) {
    return guest_call<Conv::cdecl_, uint32_t>(s, kFindPlayerPed, 0);
}

void read_ped_pos(uint32_t ped, float& x, float& y, float& z) {
    uint32_t matrix = mem::read<uint32_t>(ped + kPedMatrix);
    if (matrix) {
        x = mem::read<float>(matrix + kMatrixPos + 0);
        y = mem::read<float>(matrix + kMatrixPos + 4);
        z = mem::read<float>(matrix + kMatrixPos + 8);
    } else {
        x = mem::read<float>(ped + kPedPlacementPos + 0);
        y = mem::read<float>(ped + kPedPlacementPos + 4);
        z = mem::read<float>(ped + kPedPlacementPos + 8);
    }
}

void spawn_ped(GuestState& s, Thread& th, int ped_type, int model, float x, float y, float z,
               uint32_t& out_ped) {
    out_ped = 0;
    guest_call<Conv::cdecl_>(s, kStreamingRequestModel, model, kStreamingGameRequired);
    guest_call<Conv::cdecl_>(s, kStreamingLoadAll, false);
    state().models_loaded.insert(model);
    uint32_t ped = guest_call<Conv::cdecl_, uint32_t>(s, kPedOperatorNew, kPedSize);
    if (!ped) {
        cleo_log("ERROR: CPed operator new failed (model %d)", model);
        return;
    }
    guest_call<Conv::thiscall>(s, kPedCtor, ped, static_cast<uint32_t>(ped_type));
    guest_call<Conv::thiscall>(s, kPedSetModelIndex, ped, static_cast<uint32_t>(model));
    // Damage-proof + never streamed away + mission-created + stay in place
    // (same proven pattern as Coop's spawn_remote_ped).
    uint32_t ent = mem::read<uint32_t>(ped + kEntFlags);
    mem::write<uint32_t>(ped + kEntFlags, ent | (1u << 10));
    uint32_t phys = mem::read<uint32_t>(ped + kPhysFlags);
    mem::write<uint32_t>(ped + kPhysFlags,
                         phys | (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) |
                             (1u << 22) | (1u << 23));
    uint32_t flags = mem::read<uint32_t>(ped + kPedFlags);
    mem::write<uint32_t>(ped + kPedFlags, flags | (1u << 21));  // bStayInSamePlace
    mem::write<uint8_t>(ped + kPedCreatedBy, static_cast<uint8_t>(kCreatedByMission));
    mem::write<float>(ped + kPedHealth, 100.0f);
    guest_call<Conv::thiscall>(s, kPlaceableSetPosn, ped, std::bit_cast<uint32_t>(x),
                               std::bit_cast<uint32_t>(y), std::bit_cast<uint32_t>(z));
    guest_call<Conv::cdecl_>(s, kWorldAdd, ped);
    th.owned_peds.insert(ped);
    out_ped = ped;
}

void remove_ped(GuestState& s, Thread& th, uint32_t ped) {
    if (!ped) return;
    th.owned_peds.erase(ped);
    guest_call<Conv::cdecl_>(s, kWorldRemove, ped);
    uint32_t vtbl = mem::read<uint32_t>(ped);
    if (vtbl) {
        uint32_t dtor = mem::read<uint32_t>(vtbl);
        if (dtor) guest_call<Conv::thiscall>(s, dtor, ped, 1u);
    }
}

// ---------------------------------------------------------------------------
// Argument value resolution (per thread).
// ---------------------------------------------------------------------------
int32_t arg_int(Thread& th, const Arg& a) {
    if (!a.is_var) return a.i;
    if (a.is_global) {
        if (a.var_index < state().globals.size()) return state().globals[a.var_index];
        return 0;
    }
    if (a.var_index < th.locals.size()) return th.locals[a.var_index];
    return 0;
}

float arg_float(Thread& th, const Arg& a) {
    if (a.type == 0x06) return a.f;
    if (a.is_var) {
        int32_t bits = arg_int(th, a);
        return std::bit_cast<float>(static_cast<uint32_t>(bits));
    }
    return static_cast<float>(a.i);
}

void set_var(Thread& th, const Arg& a, int32_t v) {
    if (!a.is_var) return;
    if (a.is_global) {
        if (a.var_index < state().globals.size()) state().globals[a.var_index] = v;
    } else if (a.var_index < th.locals.size()) {
        th.locals[a.var_index] = v;
    }
}

void set_var_float(Thread& th, const Arg& a, float v) {
    set_var(th, a, static_cast<int32_t>(std::bit_cast<uint32_t>(v)));
}

// SCM pad button numbers (Sanny Builder constants) -> host PadButton.
// Best-effort mapping, unverified live: 0-3 DPad, 4 start, 5 select/back,
// 6/7 sticks, 8/9 shoulders, 10/11 triggers, 12 triangle/north, 13 circle/east,
// 14 cross/south, 15 square/west. If this mapping is wrong the only cost is
// that 00E1 never fires; jamaah still exits its wait loop via TIMERB (31 s).
bool pad_button_down(int button) {
    using PB = input::PadButton;
    static const PB kMap[16] = {PB::up,   PB::down, PB::left,  PB::right,
                                PB::start, PB::back, PB::ls,    PB::rs,
                                PB::lb,    PB::rb,   PB::lt,    PB::rt,
                                PB::north, PB::east, PB::south, PB::west};
    if (button < 0 || button > 15) return false;
    return input::pad_state().pressed(kMap[button]);
}

// Resolve a jump label to an instruction index. Label < 0 -> -label;
// label >= 0 -> absolute byte offset. Returns false if the target is not
// an instruction boundary (corrupt script / wrong jump model).
bool resolve_jump(Thread& th, int32_t label, size_t& out_index) {
    size_t target = label < 0 ? static_cast<size_t>(-label) : static_cast<size_t>(label);
    auto it = th.offset_to_index.find(target);
    if (it == th.offset_to_index.end()) return false;
    out_index = it->second;
    return true;
}

// ---------------------------------------------------------------------------
// One instruction. Returns false when the thread must stop executing this
// frame (wait hit, jump taken is fine — only wait/terminate stop the frame).
// Sets `kill` when the thread hit a fatal error and must be terminated.
// `cond_out` carries this instruction's predicate result when it ran in
// condition position (ignored otherwise).
// ---------------------------------------------------------------------------
bool exec_instr(GuestState& s, Thread& th, const Instr& ins, uint32_t now_ms, bool in_condition,
                bool& cond_out, bool& kill) {
    kill = false;
    cond_out = true;
    const auto& a = ins.args;
    switch (ins.op) {
    case 0x0001: {  // wait ms
        int32_t ms = arg_int(th, a[0]);
        th.wait_until_ms = now_ms + static_cast<uint32_t>(ms < 0 ? 0 : ms);
        th.waiting = true;
        return false;
    }
    case 0x0002: {  // goto
        size_t idx;
        if (!resolve_jump(th, arg_int(th, a[0]), idx)) {
            cleo_log("%s: bad jump target %d @%zu — terminating thread", th.name.c_str(),
                     arg_int(th, a[0]), ins.offset);
            kill = true;
            return false;
        }
        th.pc = idx;
        return true;
    }
    case 0x0006:  // set_lvar_int
        set_var(th, a[0], arg_int(th, a[1]));
        return true;
    case 0x000A:  // add_lvar_int
        set_var(th, a[0], arg_int(th, a[0]) + arg_int(th, a[1]));
        return true;
    case 0x0019:  // is_gt (INTEGER — openrw opcode_0019: ScriptInt > ScriptInt;
        // the float versions start at 0x0020). Condition.
        cond_out = arg_int(th, a[0]) > arg_int(th, a[1]);
        return true;
    case 0x004C: {  // goto_if_true
        if (th.cond_result) {
            size_t idx;
            if (!resolve_jump(th, arg_int(th, a[0]), idx)) {
                cleo_log("%s: bad jump target %d @%zu — terminating thread", th.name.c_str(),
                         arg_int(th, a[0]), ins.offset);
                kill = true;
                return false;
            }
            th.pc = idx;
        }
        return true;
    }
    case 0x004D: {  // goto_if_false
        if (!th.cond_result) {
            size_t idx;
            if (!resolve_jump(th, arg_int(th, a[0]), idx)) {
                cleo_log("%s: bad jump target %d @%zu — terminating thread", th.name.c_str(),
                         arg_int(th, a[0]), ins.offset);
                kill = true;
                return false;
            }
            th.pc = idx;
        }
        return true;
    }
    case 0x004E:  // terminate_this_script
        th.terminated = true;
        cleo_log("%s: thread ended (004E)", th.name.c_str());
        return false;
    case 0x0050: {  // gosub
        th.call_stack.push_back(th.pc + 1);
        size_t idx;
        if (!resolve_jump(th, arg_int(th, a[0]), idx)) {
            cleo_log("%s: bad gosub target %d @%zu — terminating thread", th.name.c_str(),
                     arg_int(th, a[0]), ins.offset);
            kill = true;
            return false;
        }
        th.pc = idx;
        return true;
    }
    case 0x0051: {  // return
        if (th.call_stack.empty()) {
            cleo_log("%s: return with empty call stack @%zu — terminating thread",
                     th.name.c_str(), ins.offset);
            kill = true;
            return false;
        }
        th.pc = th.call_stack.back();
        th.call_stack.pop_back();
        return true;
    }
    case 0x009A: {  // create_char pedtype model x y z -> char
        int ped_type = arg_int(th, a[0]);
        int model = arg_int(th, a[1]);
        float x = arg_float(th, a[2]);
        float y = arg_float(th, a[3]);
        float z = arg_float(th, a[4]);
        uint32_t ped = 0;
        spawn_ped(s, th, ped_type, model, x, y, z, ped);
        set_var(th, a[5], static_cast<int32_t>(ped));
        if (ped) {
            cleo_log("%s: create_char model %d type %d -> ped 0x%08x at (%.1f, %.1f, %.1f)",
                     th.name.c_str(), model, ped_type, ped, x, y, z);
        }
        return true;
    }
    case 0x00D6: {  // if flag
        int v = arg_int(th, a[0]);
        if (v == 0) {
            th.cond_remaining = 1;
            th.cond_and = true;
            th.cond_mask = true;
        } else if (v >= 1 && v <= 8) {
            th.cond_remaining = v + 1;
            th.cond_and = true;
            th.cond_mask = true;
        } else if (v >= 21 && v <= 28) {
            th.cond_remaining = v - 19;
            th.cond_and = false;
            th.cond_mask = false;
        } else {
            cleo_log("%s: bad IF flag %d @%zu — terminating thread", th.name.c_str(), v,
                     ins.offset);
            kill = true;
            return false;
        }
        return true;
    }
    case 0x00DF: {  // is_char_in_any_car — condition
        uint32_t ped = static_cast<uint32_t>(arg_int(th, a[0]));
        cond_out = ped != 0 && mem::read<uint32_t>(ped + kPedVehicle) != 0;
        return true;
    }
    case 0x00E1:  // is_button_pressed pad button — condition
        cond_out = pad_button_down(arg_int(th, a[1]));
        return true;
    case 0x00FE: {  // locate_char_any_means_3d — condition
        uint32_t ped = static_cast<uint32_t>(arg_int(th, a[0]));
        if (!ped) {
            cond_out = false;
            return true;
        }
        float px, py, pz;
        read_ped_pos(ped, px, py, pz);
        float x = arg_float(th, a[1]);
        float y = arg_float(th, a[2]);
        float z = arg_float(th, a[3]);
        float rx = arg_float(th, a[4]);
        float ry = arg_float(th, a[5]);
        float rz = arg_float(th, a[6]);
        cond_out = std::fabs(px - x) <= rx && std::fabs(py - y) <= ry && std::fabs(pz - z) <= rz;
        return true;
    }
    case 0x0110:  // clear_wanted_level (Tahap 1: no-op, logged once)
        cleo_log_once("0110-" + th.name, "%s: clear_wanted_level — not implemented in Tahap 1",
                      th.name.c_str());
        return true;
    case 0x0172: {  // get_char_heading char -> heading
        uint32_t ped = static_cast<uint32_t>(arg_int(th, a[0]));
        float h = ped ? mem::read<float>(ped + kPedCurRot) : 0.0f;
        set_var_float(th, a[1], h);
        return true;
    }
    case 0x0173: {  // set_char_heading char heading
        uint32_t ped = static_cast<uint32_t>(arg_int(th, a[0]));
        if (ped) {
            guest_call<Conv::thiscall>(s, kPlaceableSetHeading, ped,
                                       std::bit_cast<uint32_t>(arg_float(th, a[1])));
        }
        return true;
    }
    case 0x01B9:  // set_current_char_weapon (Tahap 1: no-op, logged once)
        cleo_log_once("01B9-" + th.name, "%s: set_current_char_weapon — not implemented in Tahap 1",
                      th.name.c_str());
        return true;
    case 0x01C2: {  // mark_char_as_no_longer_needed char
        uint32_t ped = static_cast<uint32_t>(arg_int(th, a[0]));
        if (ped && th.owned_peds.count(ped)) {
            remove_ped(s, th, ped);
            cleo_log("%s: removed ped 0x%08x (01C2)", th.name.c_str(), ped);
        }
        return true;
    }
    case 0x01F7:  // set_police_ignore_player (Tahap 1: no-op, logged once)
        cleo_log_once("01F7-" + th.name, "%s: set_police_ignore_player — not implemented in Tahap 1",
                      th.name.c_str());
        return true;
    case 0x0247: {  // request_model
        int model = arg_int(th, a[0]);
        guest_call<Conv::cdecl_>(s, kStreamingRequestModel, model, kStreamingGameRequired);
        guest_call<Conv::cdecl_>(s, kStreamingLoadAll, false);
        state().models_loaded.insert(model);
        return true;
    }
    case 0x0248:  // has_model_loaded — condition
        cond_out = state().models_loaded.count(arg_int(th, a[0])) != 0;
        return true;
    case 0x0256: {  // is_player_playing — condition
        uint32_t ped = player_ped(s);
        cond_out = ped != 0 && mem::read<float>(ped + kPedHealth) > 0.0f;
        return true;
    }
    case 0x038B:  // load_all_models_now
        guest_call<Conv::cdecl_>(s, kStreamingLoadAll, false);
        return true;
    case 0x0395:  // clear_area (Tahap 1: no-op, logged once)
        cleo_log_once("0395-" + th.name, "%s: clear_area — not implemented in Tahap 1",
                      th.name.c_str());
        return true;
    case 0x03A4:  // name_thread
        th.name = a[0].s;
        cleo_log("thread renamed to \"%s\" (%s)", th.name.c_str(), th.file_name.c_str());
        return true;
    case 0x03BF:  // set_player_ignored_by_everyone (Tahap 1: no-op, logged once)
        cleo_log_once("03BF-" + th.name,
                      "%s: set_player_ignored_by_everyone — not implemented in Tahap 1",
                      th.name.c_str());
        return true;
    case 0x04C4: {  // get_offset_from_char_in_world_coords char x y z -> x y z
        uint32_t ped = static_cast<uint32_t>(arg_int(th, a[0]));
        float lx = arg_float(th, a[1]);
        float ly = arg_float(th, a[2]);
        float lz = arg_float(th, a[3]);
        float wx = 0, wy = 0, wz = 0;
        if (ped) {
            uint32_t matrix = mem::read<uint32_t>(ped + kPedMatrix);
            if (matrix) {
                // CMatrix: right 0x00, up 0x10, at 0x20, pos 0x30.
                float rx = mem::read<float>(matrix + 0x00);
                float ry = mem::read<float>(matrix + 0x04);
                float rz = mem::read<float>(matrix + 0x08);
                float ux = mem::read<float>(matrix + 0x10);
                float uy = mem::read<float>(matrix + 0x14);
                float uz = mem::read<float>(matrix + 0x18);
                float ax = mem::read<float>(matrix + 0x20);
                float ay = mem::read<float>(matrix + 0x24);
                float az = mem::read<float>(matrix + 0x28);
                float px = mem::read<float>(matrix + kMatrixPos + 0);
                float py = mem::read<float>(matrix + kMatrixPos + 4);
                float pz = mem::read<float>(matrix + kMatrixPos + 8);
                wx = px + rx * lx + ux * ly + ax * lz;
                wy = py + ry * lx + uy * ly + ay * lz;
                wz = pz + rz * lx + uz * ly + az * lz;
            } else {
                // Fallback: placement pos + heading rotation.
                float px = mem::read<float>(ped + kPedPlacementPos + 0);
                float py = mem::read<float>(ped + kPedPlacementPos + 4);
                float pz = mem::read<float>(ped + kPedPlacementPos + 8);
                float h = mem::read<float>(ped + kPedCurRot);
                float c = std::cos(h), sn = std::sin(h);
                wx = px + lx * c - ly * sn;
                wy = py + lx * sn + ly * c;
                wz = pz + lz;
            }
        }
        set_var_float(th, a[4], wx);
        set_var_float(th, a[5], wy);
        set_var_float(th, a[6], wz);
        return true;
    }
    case 0x04EB:  // unknown semantics (log + no-op)
        cleo_log_once("04EB-" + th.name, "%s: opcode 04EB — semantics TBD, skipped (Tahap 1)",
                      th.name.c_str());
        return true;
    case 0x04ED:  // load_animation (IFP name; host-tracked "loaded")
        state().anims_loaded.insert(a[0].s);
        cleo_log_once("04ED-" + a[0].s, "%s: load_animation \"%s\" — marked loaded (host-tracked, "
                                        "no guest anim call in Tahap 1)",
                      th.name.c_str(), a[0].s.c_str());
        return true;
    case 0x04EE:  // has_special_actor_loaded — condition (host-tracked)
        cond_out = state().anims_loaded.count(a[0].s) != 0;
        return true;
    case 0x04EF:  // release_animation
        state().anims_loaded.erase(a[0].s);
        return true;
    case 0x0605:  // task_play_anim (Tahap 1: log + no-op; Tahap 2: guest task)
        cleo_log_once("0605-" + th.name,
                      "%s: task_play_anim \"%s\" \"%s\" — animation tasks not implemented in "
                      "Tahap 1 (logged, skipped)",
                      th.name.c_str(), a[1].s.c_str(), a[2].s.c_str());
        return true;
    case 0x0615:  // unknown semantics (log + no-op)
        cleo_log_once("0615-" + th.name, "%s: opcode 0615 — semantics TBD, skipped (Tahap 1)",
                      th.name.c_str());
        return true;
    case 0x0618:  // unknown semantics (log + no-op)
        cleo_log_once("0618-" + th.name, "%s: opcode 0618 — semantics TBD, skipped (Tahap 1)",
                      th.name.c_str());
        return true;
    case 0x061B:  // unknown semantics (log + no-op)
        cleo_log_once("061B-" + th.name, "%s: opcode 061B — semantics TBD, skipped (Tahap 1)",
                      th.name.c_str());
        return true;
    case 0x0687:  // unknown semantics (log + no-op)
        cleo_log_once("0687-" + th.name, "%s: opcode 0687 — semantics TBD, skipped (Tahap 1)",
                      th.name.c_str());
        return true;
    case 0x070D:  // unknown semantics (log + no-op)
        cleo_log_once("070D-" + th.name, "%s: opcode 070D — semantics TBD, skipped (Tahap 1)",
                      th.name.c_str());
        return true;
    case 0x0812:  // perform_animation (Tahap 1: log + no-op; Tahap 2: guest task)
        cleo_log_once("0812-" + th.name,
                      "%s: perform_animation \"%s\" \"%s\" — animation tasks not implemented in "
                      "Tahap 1 (logged, skipped)",
                      th.name.c_str(), a[1].s.c_str(), a[2].s.c_str());
        return true;
    case 0x0AB0:  // is_key_pressed vk — condition
        cond_out = input::vk_down(static_cast<uint8_t>(arg_int(th, a[0]) & 0xFF));
        return true;
    default:
        // Unreachable: decode_one only accepts opcodes in kOpArgCounts.
        cleo_log("%s: unhandled opcode %04x @%zu — terminating thread", th.name.c_str(), ins.op,
                 ins.offset);
        kill = true;
        return false;
    }
    (void)in_condition;
}

// Run one thread for this frame (up to kMaxInstrPerFrame instructions).
void tick_thread(GuestState& s, Thread& th, uint32_t now_ms) {
    if (th.terminated || th.pc >= th.instrs.size()) {
        th.terminated = true;
        return;
    }
    // TIMERA/TIMERB: locals 32/33 advance by game milliseconds.
    uint32_t dt = now_ms - th.last_timer_ms;
    th.last_timer_ms = now_ms;
    if (dt > 0 && dt < 60000) {
        th.locals[32] += static_cast<int32_t>(dt);
        th.locals[33] += static_cast<int32_t>(dt);
    }
    if (th.waiting) {
        if (now_ms < th.wait_until_ms) return;
        th.waiting = false;
    }
    constexpr int kMaxInstrPerFrame = 4096;
    for (int n = 0; n < kMaxInstrPerFrame && th.pc < th.instrs.size(); ++n) {
        const Instr& ins = th.instrs[th.pc];
        ++th.pc;  // default: fall through to the next instruction
        bool in_condition = th.cond_remaining > 0;
        bool cond_out = true;
        bool kill = false;
        bool keep_going = exec_instr(s, th, ins, now_ms, in_condition, cond_out, kill);
        if (kill || th.terminated) {
            if (kill) {
                cleo_log("%s: thread terminated by error @%zu", th.name.c_str(), ins.offset);
            }
            th.terminated = true;
            break;
        }
        if (in_condition) {
            // Accumulate this condition's result (with NOT applied), then
            // finalize conditionResult when the block is exhausted.
            bool r = ins.neg ? !cond_out : cond_out;
            if (th.cond_and) {
                th.cond_mask = th.cond_mask && r;
            } else {
                th.cond_mask = th.cond_mask || r;
            }
            if (--th.cond_remaining == 0) {
                th.cond_result = th.cond_mask;
            }
        }
        if (!keep_going) break;  // wait hit (or terminate)
    }
}

}  // namespace

void cleo_frame_tick(GuestState& s) {
    CleoState& st = state();
    static std::atomic<bool> scanned{false};
    if (!scanned.exchange(true)) {
        // One-shot scan. $PLAYER_CHAR = 0 (player index); $PLAYER_ACTOR is
        // refreshed from FindPlayerPed(0) every tick below.
        st.globals[8] = 0;
        scan_scripts();
        cleo_log("CLEO Tahap 1 active: %zu thread(s), cleo/ = %s", st.threads.size(),
                 win32::cleo_root().string().c_str());
    }
    if (st.threads.empty()) return;
    uint32_t now = game_ms();
    // Refresh $PLAYER_ACTOR (global 12) every tick: the ped pointer changes
    // on death/respawn.
    uint32_t ped = player_ped(s);
    st.globals[12] = static_cast<int32_t>(ped);
    for (auto& th : st.threads) {
        if (!th.terminated) tick_thread(s, th, now);
    }
    // Drop terminated threads' owned peds (error path only: normal scripts
    // clean up their own peds via 01C2 before looping back).
    for (auto& th : st.threads) {
        if (th.terminated && !th.owned_peds.empty()) {
            std::vector<uint32_t> left(th.owned_peds.begin(), th.owned_peds.end());
            for (uint32_t p : left) {
                remove_ped(s, th, p);
            }
            cleo_log("%s: cleaned up %zu owned ped(s) on termination", th.name.c_str(),
                     left.size());
        }
    }
}

}  // namespace ma::host::native
