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

ANDROID_MIN_API="${ANDROID_MIN_API:-29}"
ANDROID_ABI="${ANDROID_ABI:-arm64-v8a}"
case "$ANDROID_ABI" in
  arm64-v8a)
    CLANG_TRIPLE="aarch64-linux-android"
    SYSROOT_LIB_DIR="aarch64-linux-android"
    ;;
  armeabi-v7a)
    CLANG_TRIPLE="armv7a-linux-androideabi"
    SYSROOT_LIB_DIR="arm-linux-androideabi"
    ;;
  x86_64)
    CLANG_TRIPLE="x86_64-linux-android"
    SYSROOT_LIB_DIR="x86_64-linux-android"
    ;;
  *)
    echo "ERROR: Unsupported ANDROID_ABI='$ANDROID_ABI' (use arm64-v8a, armeabi-v7a, or x86_64)." >&2
    exit 1
    ;;
esac

PREBUILT_DIR="$(ls -d "$NDK_DIR"/toolchains/llvm/prebuilt/* 2>/dev/null | head -n 1 || true)"
if [ -z "$PREBUILT_DIR" ] || [ ! -d "$PREBUILT_DIR" ]; then
  echo "ERROR: NDK prebuilt toolchain directory not found inside $NDK_DIR" >&2
  exit 1
fi
TOOLCHAIN="$PREBUILT_DIR"
CC="${TOOLCHAIN}/bin/${CLANG_TRIPLE}${ANDROID_MIN_API}-clang"
CXX="${TOOLCHAIN}/bin/${CLANG_TRIPLE}${ANDROID_MIN_API}-clang++"
AR="${TOOLCHAIN}/bin/llvm-ar"
AAPT2="${BT_DIR}/aapt2"
ZIPALIGN="${BT_DIR}/zipalign"
D8="${BT_DIR}/d8"
APKSIGNER="${BT_DIR}/apksigner"
JAVAC="$(command -v javac)"
JAVA="$(command -v java)"
KEYTOOL="$(command -v keytool)"
LIBCPP_SHARED="${TOOLCHAIN}/sysroot/usr/lib/${SYSROOT_LIB_DIR}/libc++_shared.so"

LATEST_ANDROID_JAR="$(ls -d "$ANDROID_HOME"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -n 1 || true)"
ANDROID_JAR_RESOLVED=""
for candidate in \
  "${ANDROID_JAR:-}" \
  "$SCRIPT_DIR/sdk/android-33.jar" \
  "$LATEST_ANDROID_JAR"; do
  if [ -n "$candidate" ] && [ -f "$candidate" ]; then
    ANDROID_JAR_RESOLVED="$candidate"
    break
  fi
done
if [ -z "$ANDROID_JAR_RESOLVED" ]; then
  echo "ERROR: android.jar not found. Set ANDROID_JAR or install an Android SDK platform." >&2
  exit 1
fi
ANDROID_JAR="$ANDROID_JAR_RESOLVED"

OPUS_SRC=""
for candidate in \
  "${OPUS_SRC_DIR:-}" \
  "$SCRIPT_DIR/third_party/opus-1.3.1" \
  "$SCRIPT_DIR/../../third_party/opus-1.3.1"; do
  if [ -n "$candidate" ] && [ -d "$candidate/include" ] && [ -f "$candidate/opus_sources.mk" ]; then
    OPUS_SRC="$(cd "$candidate" && pwd)"
    break
  fi
done
if [ -z "$OPUS_SRC" ]; then
  echo "ERROR: Opus 1.3.1 C source directory not found. Set OPUS_SRC_DIR or place in third_party/opus-1.3.1" >&2
  exit 1
fi

rm -rf build
mkdir -p build/gen build/classes build/dex build/obj "build/jniLibs/${ANDROID_ABI}" build/test-classes

echo "[0/5] Building static Opus 1.3.1 (${ANDROID_ABI}, API ${ANDROID_MIN_API}) from $OPUS_SRC..."
mkdir -p "build/opus-${ANDROID_ABI}/inc/opus" "build/opus-${ANDROID_ABI}/obj"
cp "$OPUS_SRC"/include/*.h "build/opus-${ANDROID_ABI}/inc/opus/"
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
  out_o="build/opus-${ANDROID_ABI}/obj/${rel//\//_}.o"
  "$CC" "${OPUS_CFLAGS[@]}" -c "$OPUS_SRC/$rel" -o "$out_o"
  OPUS_OBJS+=("$out_o")
done
"$AR" rcs "build/opus-${ANDROID_ABI}/libopus.a" "${OPUS_OBJS[@]}"

echo "[1/5] Compiling libvirtualaux_opus.so (${ANDROID_ABI})..."
"$CXX" -std=c++17 -Os -DNDEBUG -fPIC -Wall -Wextra \
  -I"$SCRIPT_DIR/build/opus-${ANDROID_ABI}/inc" \
  -c "$SCRIPT_DIR/jni/opus_jni.cpp" -o build/obj/opus_jni.o

"$CXX" -shared build/obj/opus_jni.o "$SCRIPT_DIR/build/opus-${ANDROID_ABI}/libopus.a" \
  -lm -ldl -Wl,-s,--gc-sections,-soname,libvirtualaux_opus.so \
  -o "build/jniLibs/${ANDROID_ABI}/libvirtualaux_opus.so"
cp "$LIBCPP_SHARED" "build/jniLibs/${ANDROID_ABI}/libc++_shared.so"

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

"$D8" --lib "$ANDROID_JAR" --min-api "$ANDROID_MIN_API" --output build/dex \
  $(find build/classes -name '*.class')

python3 - "$ANDROID_ABI" <<'PY'
import os, sys, zipfile
abi = sys.argv[1]
jni_dir = f"build/jniLibs/{abi}"
with zipfile.ZipFile("build/unsigned.apk", "a") as zf:
    zf.write("build/dex/classes.dex", "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    for name in sorted(os.listdir(jni_dir)):
        path = os.path.join(jni_dir, name)
        if os.path.isfile(path):
            zf.write(path, f"lib/{abi}/{name}", compress_type=zipfile.ZIP_DEFLATED)
PY

if [ -x "$ZIPALIGN" ]; then
  "$ZIPALIGN" -f -p 4 build/unsigned.apk build/aligned.apk
  mv build/aligned.apk build/unsigned.apk
fi

echo "[5/5] Signing APK..."
KEYSTORE_PATH="${KEYSTORE_PATH:-debug.keystore}"
KEYSTORE_PASS="${KEYSTORE_PASS:-android}"
KEY_ALIAS="${KEY_ALIAS:-androiddebugkey}"
KEY_PASS="${KEY_PASS:-$KEYSTORE_PASS}"
KEY_DNAME="${KEY_DNAME:-CN=Virtual AUX,O=TaraKreasi,C=ID}"
if [ ! -f "$KEYSTORE_PATH" ]; then
  if [ "$KEYSTORE_PATH" = "debug.keystore" ]; then
    "$KEYTOOL" -genkeypair -v -keystore "$KEYSTORE_PATH" -storepass "$KEYSTORE_PASS" \
      -alias "$KEY_ALIAS" -keypass "$KEY_PASS" -keyalg RSA -keysize 2048 -validity 10000 \
      -dname "$KEY_DNAME"
  else
    echo "ERROR: Keystore '$KEYSTORE_PATH' not found." >&2
    exit 1
  fi
fi

"$APKSIGNER" sign --ks "$KEYSTORE_PATH" --ks-pass "pass:${KEYSTORE_PASS}" --ks-key-alias "$KEY_ALIAS" --key-pass "pass:${KEY_PASS}" \
  --v2-signing-enabled true --v3-signing-enabled true \
  --out build/virtual-aux.apk build/unsigned.apk

"$APKSIGNER" verify --print-certs build/virtual-aux.apk
ls -lh build/virtual-aux.apk
