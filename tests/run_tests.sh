#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$ROOT/router_demo"
SAMPLE="$ROOT/sample"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

fail() {
  echo "FAIL: $1" >&2
  exit 1
}

contains() {
  local haystack="$1"
  local needle="$2"
  local description="$3"
  grep -Fq -- "$needle" <<<"$haystack" || fail "$description (missing: $needle)"
}

[[ -x "$BIN" ]] || fail "router_demo executable not found; run make first"

# 1. Interface state and counters.
out="$($BIN show-interfaces --input-dir "$SAMPLE")"
contains "$out" "eth0        UP" "eth0 should be UP"
contains "$out" "1200" "eth0 RX packet counter should be shown"
contains "$out" "180500" "eth0 TX byte counter should be shown"

# 2. Active connected and static routes.
out="$($BIN show-routes --input-dir "$SAMPLE")"
contains "$out" "10.0.0.0/24" "eth0 connected route should be derived"
contains "$out" "192.168.1.0/24" "eth1 connected route should be derived"
contains "$out" "172.16.0.0/16" "next-hop static route should be active"
contains "$out" "172.16.10.0/24" "direct-egress static route should be active"

# 3. LPM must be evaluated before preference: /24 preference 20 beats /16 preference 10.
out="$($BIN explain-lookup 172.16.10.5 --input-dir "$SAMPLE")"
contains "$out" "WINNER: 172.16.10.0/24" "more-specific /24 must win"
contains "$out" "preference=20" "the selected /24 has preference 20"
contains "$out" "172.16.0.0/16 [static], preference=10" "the less-specific lower-preference route should be a candidate"
contains "$out" "Longest-prefix match is evaluated before route preference" "LPM order should be explained"

# 4. A destination covered only by /16 resolves through its next hop and interface.
out="$($BIN explain-lookup 172.16.20.5 --input-dir "$SAMPLE")"
contains "$out" "Selected route: 172.16.0.0/16" "the /16 should cover 172.16.20.5"
contains "$out" "next-hop=192.168.1.254" "the static next hop should be displayed"
contains "$out" "egress=eth1" "the next hop should resolve through eth1"

# 5. Equal-length routes use the lower preference number.
mkdir -p "$TMP/equal-prefix"
cp "$SAMPLE/interfaces.json" "$TMP/equal-prefix/interfaces.json"
cat > "$TMP/equal-prefix/static_routes.json" <<'JSON'
[
  {"prefix":"203.0.113.0/24", "egress_interface":"eth0", "preference":30},
  {"prefix":"203.0.113.0/24", "egress_interface":"eth1", "preference":5}
]
JSON
out="$($BIN explain-lookup 203.0.113.7 --input-dir "$TMP/equal-prefix")"
contains "$out" "WINNER: 203.0.113.0/24 [static], preference=5" "lower preference should win among equal prefixes"
contains "$out" "lowest preference value wins among those equal-length routes" "equal-prefix tie-break should be explained"

# 6. Event replay: link-down withdraws the connected route and makes its next-hop route inactive.
out="$($BIN replay-events --input-dir "$SAMPLE" --probe 172.16.10.5)"
contains "$out" "eth1 oper_state: UP -> DOWN" "interface state event should be applied"
contains "$out" "INACTIVE 172.16.0.0/16: next hop 192.168.1.254 is not reachable" "static next-hop route should become inactive"
contains "$out" "Result: FAILED - no active route matches this destination" "probe should fail after covering route removal"
contains "$out" "Added configured static route 172.16.20.0/24" "route_add event should be applied"
contains "$out" "rx_packets 1200 -> 1300" "interface statistics event should be applied"
contains "$out" "eth1        DOWN" "final interface state should reflect the event"

# 7. Missing-route lookup is distinguishable from a command/configuration error.
set +e
"$BIN" lookup 203.0.113.99 --input-dir "$SAMPLE" >"$TMP/no-route.out" 2>&1
status=$?
set -e
[[ "$status" -eq 2 ]] || fail "no-route lookup should exit with status 2 (got $status)"
contains "$(cat "$TMP/no-route.out")" "No route to 203.0.113.99" "no-route message should be clear"

# 8. Invalid static route that specifies both forwarding methods is rejected.
mkdir -p "$TMP/invalid"
cp "$SAMPLE/interfaces.json" "$TMP/invalid/interfaces.json"
cat > "$TMP/invalid/static_routes.json" <<'JSON'
[
  {"prefix":"203.0.113.0/24", "next_hop_ip":"192.168.1.254", "egress_interface":"eth0"}
]
JSON
set +e
"$BIN" validate --input-dir "$TMP/invalid" >"$TMP/invalid.out" 2>&1
status=$?
set -e
[[ "$status" -eq 1 ]] || fail "invalid route should exit with status 1 (got $status)"
contains "$(cat "$TMP/invalid.out")" "must contain exactly one of 'next_hop_ip' or 'egress_interface'" "invalid route validation message should be clear"

echo "PASS: all virtual-router tests passed."
