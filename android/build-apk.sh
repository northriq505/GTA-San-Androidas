#!/usr/bin/env bash
# Reproducible offline build for the Android runtime area.
# Uses only the local SDK/NDK (no Gradle download needed):
#   NDK 29.0.14206865, build-tools 34.0.0, platform android-34.
# Steps: host tests -> NDK arm64-v8a lib -> ELF checks -> APK -> verify.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
NDK="${ANDROID_NDK_ROOT:-${ANDROID_NDK:-$SDK/ndk/29.0.14206865}}"
BT_VERSION="${ANDROID_BUILD_TOOLS_VERSION:-34.0.0}"
COMPILE_SDK="${ANDROID_COMPILE_SDK:-34}"
API="${ANDROID_API:-30}"
BT="$SDK/build-tools/$BT_VERSION"
PLATFORM="$SDK/platforms/android-$COMPILE_SDK/android.jar"
TC="$NDK/build/cmake/android.toolchain.cmake"
OUT="$REPO/android/build"
FIXTURE="${MA_ANDROID_FIXTURE_LIB:-}"
GAME="${MA_ANDROID_GAME_LIB:-}"
HOST="${MA_ANDROID_HOST_LIB:-}"
READELF="${LLVM_READELF:-llvm-readelf}"
if [[ -n "$FIXTURE" && -n "$GAME" ]]; then
  echo "choose either MA_ANDROID_FIXTURE_LIB or MA_ANDROID_GAME_LIB"
  exit 64
fi
if [[ -n "$GAME" && -z "$HOST" ]]; then
  echo "MA_ANDROID_GAME_LIB needs MA_ANDROID_HOST_LIB (libma_host.so from the android-arm64 preset)"
  exit 64
fi
if [[ "$API" -lt 30 && -n "$HOST" ]]; then
  echo "libma_host.so needs API >= 30 (AImageDecoder); got ANDROID_API=$API"
  exit 64
fi
STRIP="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"

echo "== SDK=$SDK NDK=$NDK"
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${API}-clang" --version | head -1
test -f "$TC" || { echo "missing NDK toolchain $TC"; exit 1; }
test -f "$PLATFORM" || { echo "missing platform $PLATFORM"; exit 1; }
for tool in cmake ninja keytool javac zip unzip; do
  command -v "$tool" >/dev/null || { echo "missing $tool"; exit 1; }
done
command -v "$READELF" >/dev/null || { echo "missing $READELF"; exit 1; }
test -x "$BT/d8" && test -x "$BT/aapt2" && test -x "$BT/apksigner" && test -x "$BT/zipalign" \
  || { echo "missing build-tools in $BT"; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/host" "$OUT/ndk" "$OUT/apk-stage/lib/arm64-v8a" "$OUT/dex"

echo "== 1. host tests (portable runtime compiled for x86_64)"
if command -v clang++ >/dev/null; then CXX_HOST=clang++; else CXX_HOST=g++; fi
"$CXX_HOST" -std=c++17 -Wall -Wextra -I "$REPO/runtime/android/include" \
  "$REPO/runtime/android/src/guest_mem_portable.cpp" \
  "$REPO/runtime/android/src/ma_android_probe.cpp" \
  "$REPO/runtime/android/tests/test_android_assumptions.cpp" \
  -o "$OUT/host/test_android_assumptions" -ldl
T="$OUT/host/test_android_assumptions"
"$T" --check-host-assumptions
"$T" --check-android-16k
"$T" --guestmem
"$T" --probe-pending

echo "== 2. NDK build: libma_android_runtime.so (arm64-v8a, API $API)"
cmake -S "$REPO/runtime/android" -B "$OUT/ndk" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$TC" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM="android-$API"
cmake --build "$OUT/ndk"
SO="$(find "$OUT/ndk" -name 'libma_android_runtime.so' | head -1)"
test -n "$SO" || { echo "runtime .so not built"; exit 1; }
cp "$SO" "$OUT/apk-stage/lib/arm64-v8a/"
echo "SO=$SO"
if [[ -n "$FIXTURE" ]]; then
  test -f "$FIXTURE" || { echo "missing fixture $FIXTURE"; exit 1; }
  cp "$FIXTURE" "$OUT/apk-stage/lib/arm64-v8a/libma_android_fixture.so"
fi
if [[ -n "$HOST" ]]; then
  test -f "$HOST" || { echo "missing host library $HOST"; exit 1; }
  "$STRIP" --strip-debug -o "$OUT/apk-stage/lib/arm64-v8a/libma_host.so" "$HOST"
fi
if [[ -n "$GAME" ]]; then
  test -f "$GAME" || { echo "missing game library $GAME"; exit 1; }
  cp "$GAME" "$OUT/apk-stage/lib/arm64-v8a/libgta_sa_native.so"
fi
# Project files the host reads at run time (not game data): the GTA San Androidas
# manifest and the mod-settings schema. GameActivity extracts them.
mkdir -p "$OUT/apk-stage/assets/sanandroidas/manifest" "$OUT/apk-stage/assets/sanandroidas/mods"
cp "$REPO"/manifest/*.yaml "$OUT/apk-stage/assets/sanandroidas/manifest/"
cp "$REPO/mods/settings.yaml" "$OUT/apk-stage/assets/sanandroidas/mods/settings.yaml"

echo "== 3. ELF checks on the NDK artifacts (STATE1 logic, run on host)"
"$READELF" -h "$SO" | grep -E 'Class|Type|Machine'
"$T" --elf "$SO"
echo "negative control (x86_64 ET_EXEC must be rejected):"
if "$T" --elf /bin/true; then echo "ERROR: negative control passed"; exit 1; fi
if [[ -n "$FIXTURE" ]]; then
  "$T" --elf "$FIXTURE"
  "$READELF" --dyn-syms "$FIXTURE" | grep "ma_fixture_run" | grep -v UND
  "$READELF" --dyn-syms "$FIXTURE" | grep "ma_android_fixture_check" | grep -v UND
fi
if [[ -n "$HOST" ]]; then
  "$T" --elf "$HOST"
  "$READELF" -d "$HOST" | grep 'SONAME.*libma_host.so' >/dev/null || { echo "host lib SONAME is not libma_host.so"; exit 1; }
  "$READELF" --dyn-syms "$HOST" | grep 'Java_com_sanandroidas_game_GameActivity_nativeRun' >/dev/null \
    || { echo "host lib lacks the GameActivity JNI entry points"; exit 1; }
fi
if [[ -n "$GAME" ]]; then
  "$T" --elf "$GAME"
  # bionic never resolves a dlopen'ed library against its caller: the game
  # must name the host in DT_NEEDED (sa-recomp link --host-lib).
  "$READELF" -d "$GAME" | grep 'NEEDED.*libma_host.so' >/dev/null \
    || { echo "game library lacks DT_NEEDED libma_host.so: relink with sa-recomp --host-lib"; exit 1; }
fi
echo "LOAD alignment (want >= 0x4000 for 16 KiB installability):"
"$READELF" -lW "$SO" | grep -E 'LOAD|align' | head -8

echo "== 4. Java + dex"
javac -encoding UTF-8 -source 8 -target 8 -Xlint:-options -bootclasspath "$PLATFORM" -d "$OUT/apk-stage/classes" \
  "$REPO/android/app/src/main/java/com/sanandroidas/game/MainActivity.java" \
  "$REPO/android/app/src/main/java/com/sanandroidas/game/GameActivity.java" \
  "$REPO/android/app/src/main/java/com/sanandroidas/game/DriverManager.java"
"$BT/d8" --min-api "$API" --lib "$PLATFORM" --output "$OUT/dex" \
  $(find "$OUT/apk-stage/classes" -name '*.class')

echo "== 5. APK link + package"
MANIFEST="$OUT/AndroidManifest.xml"
sed -e "s/android:minSdkVersion=\"30\"/android:minSdkVersion=\"$API\"/" \
  -e "s/android:targetSdkVersion=\"34\"/android:targetSdkVersion=\"$COMPILE_SDK\"/" \
  "$REPO/android/app/src/main/AndroidManifest.xml" > "$MANIFEST"
# Launcher icon: the user's own image, kept out of git (.cache/ is ignored).
# Without one the APK keeps Android's default icon.
ICON="${MA_ANDROID_ICON:-$REPO/.cache/branding/icon.png}"
RES_FLAGS=()
if [[ -f "$ICON" ]]; then
  rm -rf "$OUT/res" "$OUT/res-flat" && mkdir -p "$OUT/res/mipmap-xxxhdpi" "$OUT/res-flat"
  # 192 px is xxxhdpi launcher size; fall back to the original if PIL is absent.
  python3 -I -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).convert("RGBA").resize((192, 192), Image.LANCZOS).save(sys.argv[2])' \
    "$ICON" "$OUT/res/mipmap-xxxhdpi/ic_launcher.png" 2>/dev/null || cp "$ICON" "$OUT/res/mipmap-xxxhdpi/ic_launcher.png"
  "$BT/aapt2" compile -o "$OUT/res-flat" "$OUT/res/mipmap-xxxhdpi/ic_launcher.png"
  RES_FLAGS=("$OUT"/res-flat/*.flat)
  sed -i 's|<application|<application android:icon="@mipmap/ic_launcher"|' "$MANIFEST"
  echo "   launcher icon: $ICON"
fi
"$BT/aapt2" link -o "$OUT/app-unsigned.apk" -I "$PLATFORM" \
  --manifest "$MANIFEST" --min-sdk-version "$API" --target-sdk-version "$COMPILE_SDK" \
  -A "$OUT/apk-stage/assets" "${RES_FLAGS[@]}"
cp "$OUT/dex/classes.dex" "$OUT/apk-stage/classes.dex"
(cd "$OUT/apk-stage" && zip -g -9 ../app-unsigned.apk classes.dex)
(cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk lib/arm64-v8a/libma_android_runtime.so)
if [[ -n "$FIXTURE" ]]; then
  (cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk lib/arm64-v8a/libma_android_fixture.so)
fi
if [[ -n "$HOST" ]]; then
  (cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk lib/arm64-v8a/libma_host.so)
fi
if [[ -n "$GAME" ]]; then
  (cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk lib/arm64-v8a/libgta_sa_native.so)
fi
if [[ -n "$HOST" ]] && "$READELF" -d "$HOST" | grep -q 'NEEDED.*libGLESv2_angle.so'; then
  # The host was linked against ANGLE (MA_ANDROID_ANGLE_DIR): bundle it.
  ANGLE_DIR="${MA_ANDROID_ANGLE_DIR:-$REPO/.cache/angle-device}"
  for l in libEGL_angle.so libGLESv2_angle.so; do
    [[ -f "$ANGLE_DIR/$l" ]] || { echo "host needs $l but $ANGLE_DIR/$l is missing"; exit 1; }
    cp "$ANGLE_DIR/$l" "$OUT/apk-stage/lib/arm64-v8a/$l"
    (cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk "lib/arm64-v8a/$l")
  done
fi
# DRV: adrenotools hook libs for custom Vulkan drivers (task DRV). Built with
# third_party/adrenotools/build-hooks.sh; optional — the app falls back to the
# system driver when they are absent.
HOOK_DIR="${MA_ANDROID_HOOK_DIR:-$REPO/third_party/adrenotools/out-arm64-v8a}"
for l in libhook_impl.so libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so; do
  if [[ -f "$HOOK_DIR/$l" ]]; then
    cp "$HOOK_DIR/$l" "$OUT/apk-stage/lib/arm64-v8a/$l"
    (cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk "lib/arm64-v8a/$l")
  fi
done
# VK-DEV: opt-in validation-layer packaging (OFF by default). Set
# MA_ANDROID_VALIDATION_LIB=/tmp/.../libVkLayer_khronos_validation.so (temp APK
# packaging dir only, never committed) to bundle the Khronos layer; run with
# MA_VK_VALIDATION=1 to capture VUIDs on device.
if [[ -n "${MA_ANDROID_VALIDATION_LIB:-}" && -f "$MA_ANDROID_VALIDATION_LIB" ]]; then
  cp "$MA_ANDROID_VALIDATION_LIB" "$OUT/apk-stage/lib/arm64-v8a/libVkLayer_khronos_validation.so"
  (cd "$OUT/apk-stage" && zip -g -0 ../app-unsigned.apk "lib/arm64-v8a/libVkLayer_khronos_validation.so")
fi

echo "== 6. align + debug-sign (throwaway key, generated locally)"
"$BT/zipalign" --help 2>&1 | grep -m2 -i 'page' || true
if "$BT/zipalign" --help 2>&1 | grep -q '\-P'; then
  "$BT/zipalign" -f -P 16 4 "$OUT/app-unsigned.apk" "$OUT/app-aligned.apk"
  "$BT/zipalign" -c -P 16 4 "$OUT/app-aligned.apk"
else
  "$BT/zipalign" -f -p 4 "$OUT/app-unsigned.apk" "$OUT/app-aligned.apk"
  "$BT/zipalign" -c -p 4 "$OUT/app-aligned.apk"
fi
# The key persists across builds (git-ignored .cache/): a new key per build
# would make every update fail with INSTALL_FAILED_UPDATE_INCOMPATIBLE, and
# uninstalling to recover would delete the imported game data in files/game.
KEYSTORE="${MA_ANDROID_KEYSTORE:-$REPO/.cache/android-debug.keystore}"
if [[ ! -f "$KEYSTORE" ]]; then
  mkdir -p "$(dirname "$KEYSTORE")"
  keytool -genkeypair -keystore "$KEYSTORE" -alias androiddebugkey \
    -keyalg RSA -keysize 2048 -validity 10000 -storepass android -keypass android \
    -dname "CN=Android Debug,O=SanAndroidas,C=US" >/dev/null 2>&1
fi
"$BT/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
  --min-sdk-version "$API" --out "$OUT/GTASanAndroidas.apk" "$OUT/app-aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT/GTASanAndroidas.apk" | head -5

echo "== 7. APK contents"
unzip -l "$OUT/GTASanAndroidas.apk"
ls -la "$OUT/GTASanAndroidas.apk"
echo BUILD_OK "$OUT/GTASanAndroidas.apk"
