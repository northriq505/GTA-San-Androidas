#!/usr/bin/env bash
# Imports the user's own PC 1.0 US game folder into the installed personal
# APK's private storage (files/game), where libma_host.so reads it with plain
# file I/O. Nothing is copied to shared storage and nothing is uploaded.
#
# Usage: tools/android/import-game.sh <game dir> [--serial SERIAL]
# Needs: the APK from tools/android/build-game-apk.sh installed (it is
# debuggable, which is what `run-as` requires), adb, and a desktop build of
# sa-verify (cmake --build --preset linux-dev).
set -euo pipefail

PKG=com.sanandroidas.game
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
GAME_DIR=""
ADB=(adb)
while [[ $# -gt 0 ]]; do
    case "$1" in
        --serial) ADB=(adb -s "$2"); shift 2 ;;
        -*) echo "unknown option $1" >&2; exit 64 ;;
        *) GAME_DIR="$1"; shift ;;
    esac
done
[[ -d "$GAME_DIR" ]] || { echo "usage: $0 <game dir> [--serial SERIAL]" >&2; exit 64; }

SA_VERIFY="${SA_VERIFY:-$REPO/build/linux-dev/tools/pe-inspect/sa-verify}"
[[ -x "$SA_VERIFY" ]] || { echo "sa-verify not built: $SA_VERIFY" >&2; exit 66; }
EXE="$(find "$GAME_DIR" -maxdepth 1 -iname gta_sa.exe | head -1)"
[[ -n "$EXE" ]] || { echo "no gta_sa.exe in $GAME_DIR" >&2; exit 66; }

echo "== 1. verify the local copy"
"$SA_VERIFY" "$EXE"
local_sha="$(sha256sum "$EXE" | cut -d' ' -f1)"

echo "== 2. device and app"
"${ADB[@]}" get-state >/dev/null
"${ADB[@]}" shell getprop ro.product.model
"${ADB[@]}" shell pm path "$PKG" >/dev/null || { echo "$PKG is not installed" >&2; exit 69; }
"${ADB[@]}" shell run-as "$PKG" true || { echo "run-as $PKG failed (APK must be debuggable)" >&2; exit 69; }

echo "== 3. stream the folder into files/game (tar over adb exec-in, no shared storage)"
"${ADB[@]}" shell run-as "$PKG" sh -c "'rm -rf files/game.partial && mkdir -p files/game.partial'"
tar -C "$GAME_DIR" -cf - . | "${ADB[@]}" exec-in run-as "$PKG" sh -c 'tar -x -C files/game.partial -f -'

echo "== 4. check on device, then publish atomically"
remote_exe="$("${ADB[@]}" shell run-as "$PKG" sh -c "'cd files/game.partial && ls | grep -i -x gta_sa.exe'" | tr -d '\r')"
[[ -n "$remote_exe" ]] || { echo "gta_sa.exe missing on device after copy" >&2; exit 1; }
remote_sha="$("${ADB[@]}" shell run-as "$PKG" sha256sum "files/game.partial/$remote_exe" | cut -d' ' -f1 | tr -d '\r')"
if [[ "$remote_sha" != "$local_sha" ]]; then
    echo "sha256 mismatch: local $local_sha device $remote_sha" >&2
    exit 1
fi
local_files="$(find "$GAME_DIR" -type f | wc -l)"
remote_files="$("${ADB[@]}" shell run-as "$PKG" sh -c "'find files/game.partial -type f | wc -l'" | tr -d '\r ')"
if [[ "$remote_files" != "$local_files" ]]; then
    echo "file count mismatch: local $local_files device $remote_files" >&2
    exit 1
fi
# Per-file size check (added 2026-12-11 after a truncated gta3.img slipped
# through: exe SHA + file count both passed while models/gta3.img on the
# phone was only 202,869,760 of 940,064,768 bytes — a tar stream over flaky
# USB wrote it partially and tar's Unexpected EOF was never checked).
# Sizes catch any partial write; filenames are compared too.
echo "== 4b. per-file size check (local vs device)"
(cd "$GAME_DIR" && find . -type f | sort | while read -r f; do s=$(wc -c < "$f"); echo "$s|$f"; done) > /tmp/sa-import-local-sizes.txt
"${ADB[@]}" shell run-as "$PKG" sh -c "'cd files/game.partial && find . -type f | sort | while read -r f; do s=\$(wc -c < \"\$f\"); echo \"\$s|\$f\"; done'" | tr -d '\r' > /tmp/sa-import-remote-sizes.txt
if ! diff -u /tmp/sa-import-local-sizes.txt /tmp/sa-import-remote-sizes.txt > /tmp/sa-import-size-diff.txt; then
    echo "per-file size mismatch (truncated/corrupt file on device):" >&2
    grep '^[+-][0-9]' /tmp/sa-import-size-diff.txt | head -20 >&2
    echo "full diff: /tmp/sa-import-size-diff.txt (local list: /tmp/sa-import-local-sizes.txt)" >&2
    exit 1
fi
echo "size check OK: $local_files files match"
"${ADB[@]}" shell run-as "$PKG" sh -c "'rm -rf files/game && mv files/game.partial files/game'"
echo "IMPORT_OK files=$local_files sha256=$local_sha"
echo "start: ${ADB[*]} shell am start -n $PKG/.GameActivity && ${ADB[*]} logcat -s SanAndroidas:V"
