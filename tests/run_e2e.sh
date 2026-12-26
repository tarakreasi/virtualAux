#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mkdir -p "$ROOT_DIR/tests/build"

echo "[1/5] Clean-room static audit for zero proprietary legacy markers in source code..."
if grep -rnE '0xAA.*0x55|0x63|30718|Barix|QZAClient|com\.ippa' \
  "$ROOT_DIR/receiver/src" \
  "$ROOT_DIR/sender/src" \
  "$ROOT_DIR/virtual_aux_app"; then
  echo "ERROR: Proprietary legacy marker found in open_tarakreasi code!" >&2
  exit 1
fi
echo "Clean-room audit PASS (zero legacy opcodes/ports/identifiers)."

echo "[2/5] Running Receiver & Sender C++ host unit tests..."
make -C "$ROOT_DIR/receiver" test
make -C "$ROOT_DIR/sender" test

echo "[3/5] Running Go Desktop unit & self-loopback tests (uncached)..."
(cd "$ROOT_DIR/virtual_aux_app/desktop" && go test -tags nolibopusfile -count=1 -v ./...)

echo "[4/5] Running Android build + JVM protocol tests..."
"$ROOT_DIR/virtual_aux_app/android/build.sh"

echo "[5/5] Building and running C++ <-> Go Cross-Component Live E2E bridge..."
g++ -std=c++17 -O2 -Wall -Wextra -DVIRTUAL_AUX_HOST_TEST=1 -DE2E_ROLE_RX=1 \
  -o "$ROOT_DIR/tests/build/e2e_rx_bridge" \
  "$ROOT_DIR/tests/e2e_bridge.cpp" \
  "$ROOT_DIR/receiver/src/config.cpp" \
  "$ROOT_DIR/receiver/src/control_http.cpp" \
  "$ROOT_DIR/receiver/src/jitter_opus_rx.cpp" \
  "$ROOT_DIR/receiver/src/net_w5500.cpp" \
  $(pkg-config --libs opus) -lpthread

g++ -std=c++17 -O2 -Wall -Wextra -DVIRTUAL_AUX_HOST_TEST=1 -DE2E_ROLE_TX=1 \
  -o "$ROOT_DIR/tests/build/e2e_tx_bridge" \
  "$ROOT_DIR/tests/e2e_bridge.cpp" \
  "$ROOT_DIR/sender/src/config.cpp" \
  "$ROOT_DIR/sender/src/net_w5500.cpp" \
  "$ROOT_DIR/sender/src/opus_rtp_tx.cpp" \
  $(pkg-config --libs opus) -lpthread

read -r CTRL_PORT RTP_PORT < <(python3 - <<'PY'
import socket
s1 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s1.bind(('127.0.0.1', 0))
s2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s2.bind(('127.0.0.1', 0))
print(s1.getsockname()[1], s2.getsockname()[1])
s1.close()
s2.close()
PY
)

"$ROOT_DIR/tests/build/e2e_rx_bridge" "$CTRL_PORT" "$RTP_PORT" 12000 &
RX_PID=$!
trap 'kill $RX_PID 2>/dev/null || true' EXIT
sleep 0.3

# 1. Go Desktop <-> C++ Hardware Bridge E2E
(cd "$ROOT_DIR/virtual_aux_app/desktop" && \
  VAUX_CPP_BRIDGE="$ROOT_DIR/tests/build/e2e_tx_bridge" \
  VAUX_CPP_RX_CTRL="$CTRL_PORT" \
  go test -tags "e2e nolibopusfile" -count=1 -v -run TestCrossComponentCppAndGoE2E ./...)

# 2. Hardware Point-to-Point PCM24 Standard (5ms) & Ultra-Low-Latency Direct-Cable (2ms) live E2E
"$ROOT_DIR/tests/build/e2e_tx_bridge" 127.0.0.1 "$CTRL_PORT" 2 0 pcm24 0
"$ROOT_DIR/tests/build/e2e_tx_bridge" 127.0.0.1 "$CTRL_PORT" 2 0 pcm24 1

# 3. Android Java Protocol <-> C++ Hardware Bridge Live E2E (bidirectional TCP HTTP + UDP RTP)
java -ea -cp "$ROOT_DIR/virtual_aux_app/android/build/test-classes" \
  VirtualAuxLiveSocketE2ETest "$CTRL_PORT" "$ROOT_DIR/tests/build/e2e_tx_bridge"

kill "$RX_PID" 2>/dev/null || true
wait "$RX_PID" 2>/dev/null || true
echo "ALL_CROSS_COMPONENT_E2E_PASS"
