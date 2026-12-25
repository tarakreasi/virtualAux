#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

ANDROID_HOME="${ANDROID_HOME:-$HOME/Android/sdk}"
if [ ! -d "$ANDROID_HOME" ]; then
  echo "ERROR: ANDROID_HOME ($ANDROID_HOME) not found." >&2
  exit 1
fi

BT_DIR="$(ls -d "$ANDROID_HOME"/build-tools/* 2>/dev/null | sort -V | tail -n 1 || true)"
NDK_DIR="$(ls -d "$ANDROID_HOME"/ndk/* 2>/dev/null | sort -V | tail -n 1 || true)"
if [ -z "$BT_DIR" ] || [ -z "$NDK_DIR" ]; then
  echo "ERROR: Android build-tools or NDK missing inside $ANDROID_HOME" >&2
  exit 1
fi

TOOLCHAIN="$NDK_DIR/toolchains/llvm/prebuilt/linux-x86_64"
CC="${TOOLCHAIN}/bin/aarch64-linux-android29-clang"
CXX="${TOOLCHAIN}/bin/aarch64-linux-android29-clang++"
AR="${TOOLCHAIN}/bin/llvm-ar"
AAPT2="${BT_DIR}/aapt2"
ZIPALIGN="${BT_DIR}/zipalign"
D8="${BT_DIR}/d8"
APKSIGNER="${BT_DIR}/apksigner"
JAVAC="$(command -v javac)"
JAVA="$(command -v java)"
KEYTOOL="$(command -v keytool)"
LIBCPP_SHARED="${TOOLCHAIN}/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so"

ANDROID_JAR=""
for candidate in \
  "$SCRIPT_DIR/sdk/android-33.jar" \
  "$ANDROID_HOME/platforms/android-33/android.jar" \
  "$SCRIPT_DIR/../../../ippa-android-caster-apk/sdk/android-33.jar"; do
  if [ -f "$candidate" ]; then
    ANDROID_JAR="$candidate"
    break
  fi
done
if [ -z "$ANDROID_JAR" ]; then
  echo "ERROR: android-33.jar not found." >&2
  exit 1
fi

OPUS_SRC=""
for candidate in \
  "$SCRIPT_DIR/../../../BGM/build-opus/opus-1.3.1" \
  "$SCRIPT_DIR/third_party/opus-1.3.1"; do
  if [ -d "$candidate/include" ] && [ -f "$candidate/opus_sources.mk" ]; then
    OPUS_SRC="$(cd "$candidate" && pwd)"
    break
  fi
done
if [ -z "$OPUS_SRC" ]; then
  echo "ERROR: Opus 1.3.1 C source directory not found." >&2
  exit 1
fi

rm -rf build
mkdir -p build/gen build/classes build/dex build/obj build/jniLibs/arm64-v8a build/test-classes

echo "[0/5] Building static Opus 1.3.1 (arm64-v8a) from $OPUS_SRC..."
mkdir -p build/opus-arm64/inc/opus build/opus-arm64/obj
cp "$OPUS_SRC"/include/*.h build/opus-arm64/inc/opus/
OPUS_SRCS=()
while IFS= read -r rel; do
  [ -n "$rel" ] && OPUS_SRCS+=("$rel")
done < <(python3 - "$OPUS_SRC" <<'PY'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
wanted = {"CELT_SOURCES", "SILK_SOURCES", "SILK_SOURCES_FLOAT", "OPUS_SOURCES", "OPUS_SOURCES_FLOAT"}
for mk in ["celt_sources.mk", "silk_sources.mk", "opus_sources.mk"]:
    txt = (root / mk).read_text().replace("\\\n", " ")
    for line in txt.splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if k.strip() in wanted:
            for item in v.split():
                if item.endswith(".c"):
                    print(item)
PY
)
OPUS_CFLAGS=(
  -Os -DNDEBUG -fPIC -ffunction-sections -fdata-sections
  -DOPUS_BUILD -DVAR_ARRAYS -DFLOATING_POINT -DHAVE_LRINTF -DHAVE_LRINT
  -D_FORTIFY_SOURCE=2 -w
  -I"$OPUS_SRC" -I"$OPUS_SRC/include" -I"$OPUS_SRC/celt"
  -I"$OPUS_SRC/silk" -I"$OPUS_SRC/silk/float"
)
OPUS_OBJS=()
for rel in "${OPUS_SRCS[@]}"; do
  out_o="build/opus-arm64/obj/${rel//\//_}.o"
  "$CC" "${OPUS_CFLAGS[@]}" -c "$OPUS_SRC/$rel" -o "$out_o"
  OPUS_OBJS+=("$out_o")
done
"$AR" rcs build/opus-arm64/libopus.a "${OPUS_OBJS[@]}"

echo "[1/5] Compiling libvirtualaux_opus.so (arm64-v8a)..."
"$CXX" -std=c++17 -Os -DNDEBUG -fPIC -Wall -Wextra \
  -I"$SCRIPT_DIR/build/opus-arm64/inc" \
  -c "$SCRIPT_DIR/jni/opus_jni.cpp" -o build/obj/opus_jni.o

"$CXX" -shared build/obj/opus_jni.o "$SCRIPT_DIR/build/opus-arm64/libopus.a" \
  -lm -ldl -Wl,-s,--gc-sections,-soname,libvirtualaux_opus.so \
  -o build/jniLibs/arm64-v8a/libvirtualaux_opus.so
cp "$LIBCPP_SHARED" build/jniLibs/arm64-v8a/libc++_shared.so

echo "[2/5] Running JVM protocol & live socket unit tests..."
"$JAVAC" -source 11 -target 11 -d build/test-classes \
  src/com/tarakreasi/virtualaux/VirtualAuxProtocol.java \
  tests/VirtualAuxProtocolTest.java \
  tests/VirtualAuxLiveSocketE2ETest.java
"$JAVA" -ea -cp build/test-classes VirtualAuxProtocolTest
"$JAVA" -ea -cp build/test-classes VirtualAuxLiveSocketE2ETest

echo "[3/5] Compiling Android resources with aapt2..."
"$AAPT2" compile --dir res -o build/res.zip
"$AAPT2" link -I "$ANDROID_JAR" --manifest AndroidManifest.xml \
  --java build/gen -o build/unsigned.apk build/res.zip --auto-add-overlay

echo "[4/5] Compiling Java sources and dexing with d8..."
"$JAVAC" -source 11 -target 11 -classpath "$ANDROID_JAR" -d build/classes \
  build/gen/com/tarakreasi/virtualaux/R.java \
  src/com/tarakreasi/virtualaux/OpusNative.java \
  src/com/tarakreasi/virtualaux/VirtualAuxProtocol.java \
  src/com/tarakreasi/virtualaux/MdnsHelper.java \
  src/com/tarakreasi/virtualaux/VirtualAuxService.java \
  src/com/tarakreasi/virtualaux/MainActivity.java

"$D8" --lib "$ANDROID_JAR" --min-api 29 --output build/dex \
  $(find build/classes -name '*.class')

python3 - <<'PY'
import os, zipfile
with zipfile.ZipFile("build/unsigned.apk", "a") as zf:
    zf.write("build/dex/classes.dex", "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    for name in sorted(os.listdir("build/jniLibs/arm64-v8a")):
        path = os.path.join("build/jniLibs/arm64-v8a", name)
        if os.path.isfile(path):
            zf.write(path, f"lib/arm64-v8a/{name}", compress_type=zipfile.ZIP_DEFLATED)
PY

if [ -x "$ZIPALIGN" ]; then
  "$ZIPALIGN" -f -p 4 build/unsigned.apk build/aligned.apk
  mv build/aligned.apk build/unsigned.apk
fi

echo "[5/5] Signing APK..."
if [ ! -f debug.keystore ]; then
  "$KEYTOOL" -genkeypair -v -keystore debug.keystore -storepass android \
    -alias androiddebugkey -keypass android -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Virtual AUX,O=TaraKreasi,C=ID"
fi

"$APKSIGNER" sign --ks debug.keystore --ks-pass pass:android --key-pass pass:android \
  --v2-signing-enabled true --v3-signing-enabled true \
  --out build/virtual-aux.apk build/unsigned.apk

"$APKSIGNER" verify --print-certs build/virtual-aux.apk
ls -lh build/virtual-aux.apk
