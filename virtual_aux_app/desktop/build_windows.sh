#!/usr/bin/env bash
set -euo pipefail

# Cross-compile self-contained Windows 64-bit VirtualAUX.exe from Linux (MinGW-w64 + static Opus 1.3.1)
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

CC="${WIN_CC:-x86_64-w64-mingw32-gcc}"
AR="${WIN_AR:-x86_64-w64-mingw32-ar}"
WINDRES="${WIN_WINDRES:-x86_64-w64-mingw32-windres}"

for tool in "$CC" "$AR" "$WINDRES" go python3; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "ERROR: Required tool '$tool' not found in PATH." >&2
    exit 1
  fi
done

OPUS_SRC=""
for candidate in \
  "${OPUS_SRC_DIR:-}" \
  "$SCRIPT_DIR/../../../BGM/build-opus/opus-1.3.1" \
  "$SCRIPT_DIR/third_party/opus-1.3.1"; do
  if [ -n "$candidate" ] && [ -d "$candidate/include" ] && [ -f "$candidate/opus_sources.mk" ]; then
    OPUS_SRC="$(cd "$candidate" && pwd)"
    break
  fi
done
if [ -z "$OPUS_SRC" ]; then
  echo "ERROR: Opus 1.3.1 C source directory not found. Set OPUS_SRC_DIR or place in third_party/opus-1.3.1" >&2
  exit 1
fi

mkdir -p build/win-opus/inc/opus build/win-opus/obj build/win-res

echo "[1/4] Building static Windows x86_64 libopus.a from $OPUS_SRC..."
cp "$OPUS_SRC"/include/*.h build/win-opus/inc/opus/
cp "$OPUS_SRC"/include/*.h build/win-opus/inc/

if [ ! -f build/win-opus/libopus.a ]; then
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
    -O2 -DNDEBUG -ffunction-sections -fdata-sections
    -DOPUS_BUILD -DVAR_ARRAYS -DFLOATING_POINT -DHAVE_LRINTF -DHAVE_LRINT
    -w
    -I"$OPUS_SRC" -I"$OPUS_SRC/include" -I"$OPUS_SRC/celt"
    -I"$OPUS_SRC/silk" -I"$OPUS_SRC/silk/float"
  )
  OPUS_OBJS=()
  for rel in "${OPUS_SRCS[@]}"; do
    out_o="build/win-opus/obj/${rel//\//_}.o"
    "$CC" "${OPUS_CFLAGS[@]}" -c "$OPUS_SRC/$rel" -o "$out_o"
    OPUS_OBJS+=("$out_o")
  done
  "$AR" rcs build/win-opus/libopus.a "${OPUS_OBJS[@]}"
fi

cat > build/win-opus/opus.pc <<EOF
prefix=$SCRIPT_DIR/build/win-opus
libdir=\${prefix}
includedir=\${prefix}/inc

Name: Opus
Description: Static Opus audio codec for Windows cross-build
Version: 1.3.1
Libs: -L\${libdir} -lopus -lm
Cflags: -I\${includedir} -I\${includedir}/opus
EOF

echo "[2/4] Generating Windows icon (.ico), DPI manifest, and resource (.syso)..."
python3 - <<'PY'
import math, struct, zlib, pathlib

def make_png(sz):
    raw = bytearray()
    bg = (15, 23, 42, 255)
    border = (47, 129, 247, 255)
    bar_heights = [16, 30, 40, 26, 18]
    bar_colors = [
        (56, 189, 248, 255),
        (47, 129, 247, 255),
        (34, 197, 94, 255),
        (47, 129, 247, 255),
        (56, 189, 248, 255),
    ]
    scale = sz / 64.0
    rad = 14.0 * scale
    for y in range(sz):
        raw.append(0)
        for x in range(sz):
            dx = max(0.0, rad - x, x - (sz - 1 - rad))
            dy = max(0.0, rad - y, y - (sz - 1 - rad))
            dist = math.hypot(dx, dy)
            px = (0, 0, 0, 0)
            if dist <= rad:
                bw = max(1.5, 2.2 * scale)
                if dist >= rad - bw or x < bw or x >= sz - bw or y < bw or y >= sz - bw:
                    px = border
                else:
                    px = bg
                    for bi, bh in enumerate(bar_heights):
                        x0 = (12 + bi * 9) * scale
                        x1 = x0 + 5 * scale
                        y0 = (64 - bh) * 0.5 * scale
                        y1 = y0 + bh * scale
                        if x0 <= x < x1 and y0 <= y < y1:
                            px = bar_colors[bi]
                            break
            raw.extend(px)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", sz, sz, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")

sizes = [16, 32, 48, 64]
pngs = [make_png(s) for s in sizes]
header = struct.pack("<HHH", 0, 1, len(sizes))
entries = bytearray()
offset = 6 + 16 * len(sizes)
for s, data in zip(sizes, pngs):
    entries.extend(struct.pack("<BBBBHHII", s if s < 256 else 0, s if s < 256 else 0, 0, 0, 1, 32, len(data), offset))
    offset += len(data)
out = pathlib.Path("build/win-res/virtualaux.ico")
out.write_bytes(header + bytes(entries) + b"".join(pngs))
PY

cat > build/win-res/virtualaux.manifest <<'EOF'
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity version="1.0.0.0" processorArchitecture="amd64" name="TaraKreasi.VirtualAUX" type="win32"/>
  <description>Virtual AUX - Open Source LAN Audio Extension</description>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
    </windowsSettings>
  </application>
</assembly>
EOF

cat > build/win-res/virtualaux.rc <<'EOF'
1 ICON "build/win-res/virtualaux.ico"
1 24 "build/win-res/virtualaux.manifest"
EOF

"$WINDRES" -O coff -F pe-x86-64 -i build/win-res/virtualaux.rc -o rsrc_windows_amd64.syso
trap 'rm -f "$SCRIPT_DIR/rsrc_windows_amd64.syso"' EXIT

echo "[3/4] Compiling standalone Windows 64-bit VirtualAUX.exe..."
GOOS=windows GOARCH=amd64 CGO_ENABLED=1 \
  CC="$CC" \
  PKG_CONFIG_LIBDIR="$SCRIPT_DIR/build/win-opus" \
  CGO_CFLAGS="-O2" \
  CGO_LDFLAGS="-static-libgcc" \
  GOPROXY="${GOPROXY:-off}" \
  go build -tags nolibopusfile -trimpath -ldflags="-s -w -H=windowsgui" -o build/VirtualAUX.exe .

echo "[4/4] Verifying Windows PE64 binary & DLL imports..."
file build/VirtualAUX.exe
x86_64-w64-mingw32-objdump -p build/VirtualAUX.exe | grep "DLL Name:" || true
ls -lh build/VirtualAUX.exe
echo "WINDOWS_BUILD_PASS"
