#pragma once

#include "../abi.hpp"

namespace ma::host::native {

// CLEO runtime, Tahap 1 (2026-12-11): runs PC CLEO .cs scripts (SCM bytecode)
// inside GTA San Androidas. Called once per in-game frame from sp_frame_pacing
// (silentpatch.cpp). The first call scans <game_dir.parent>/cleo/*.cs
// (Android_unprotected/.../cleo/, beside modloader/) and starts one thread per
// file. Scripts are NOT the game's own main.scm: they share a host-side global
// variable space ($PLAYER_CHAR = global 8 = player index 0, $PLAYER_ACTOR =
// global 12 = player ped pointer, refreshed every tick).
//
// Tahap 1 scope: interpreter + loader + the opcode set the jamaah.cs test
// script needs (see cleo.cpp kOpArgCounts). Unknown opcodes terminate their
// thread with a log line — never a crash, never a blind skip (an unknown
// opcode's length cannot be known, so skipping is unsafe).
void cleo_frame_tick(GuestState& s);

}  // namespace ma::host::native
