# Virtual Router Simulator (C++17)

A small, explainable, user-space IPv4 router simulator that implements connected and static routes, longest-prefix-match lookup, interface statistics, and file-based event replay/watch mode.

The implementation is intentionally kept in **one C++ source file** and has **no third-party JSON dependency**. It does not forward real packets or modify the host's routing table.

## 1. Requirements

- Linux, macOS, or another environment with a C++17 compiler.
- GCC or Clang and `make`.
- No `sudo`, root privileges, kernel modules, network drivers, or privileged NIC access.

## 2. Build

From the project directory:

```bash
make
```

This builds `router_demo` using:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic router_demo.cpp -o router_demo
```

To remove the executable and rebuild:

```bash
make clean
make
```

## 3. Run the sample commands

All examples below use the included `sample/` directory.

```bash
# Show interface state and counters
./router_demo show-interfaces --input-dir ./sample

# Show connected and currently active static routes
./router_demo show-routes --input-dir ./sample

# Perform a route lookup
./router_demo lookup 172.16.10.5 --input-dir ./sample

# Explain the matching routes and why one wins
./router_demo explain-lookup 172.16.10.5 --input-dir ./sample

# Validate/load the configuration and report inactive static routes
./router_demo validate --input-dir ./sample

# Replay events in timestamp order; probe a destination after each event
./router_demo replay-events --input-dir ./sample --probe 172.16.10.5

# Poll events.json every second until Ctrl+C
./router_demo watch-events --input-dir ./sample --poll-ms 1000
```

`watch-events` also supports `--max-polls N` for a bounded run, useful for a short demonstration:

```bash
./router_demo watch-events --input-dir ./sample --poll-ms 1000 --max-polls 2
```

The watcher processes events already present at startup, then processes newly appended array entries. For predictable watch behavior, append events in timestamp order and keep the file as a valid JSON array. The watcher re-reads the file at each poll; it does not tail arbitrary non-JSON text.

## 4. CLI commands

| Command | Purpose |
|---|---|
| `show-interfaces` | Prints each interface's effective, administrative, and operational state plus RX/TX packets/bytes, drops, and errors. |
| `show-routes` | Prints active connected and static routes, then explains configured static routes that are currently inactive. |
| `lookup IPv4` | Returns the winning route or reports that no active route matches. |
| `explain-lookup IPv4` | Lists matching routes and explains longest-prefix match, preference tie-breaking, egress interface, and lookup failure. |
| `validate` | Confirms that the files load and reports routes which cannot currently be activated. |
| `replay-events` | Applies all events in timestamp order and prints route recomputation results. |
| `watch-events` | Polls the event file and applies newly present events. |

A lookup with no matching route exits with status `2`. Invalid input, malformed JSON, missing required files, or unknown commands exit with status `1`.

## 5. Input files

The input directory must contain:

- `interfaces.json`
- `static_routes.json`
- `events.json` (required for replay/watch commands)

### `interfaces.json`

Each interface has a name, IPv4 address/prefix, admin and oper states, and optional counters:

```json
[
  {
    "name": "eth0",
    "ip_prefix": "10.0.0.1/24",
    "admin_state": "up",
    "oper_state": "up",
    "rx_packets": 1200,
    "tx_packets": 980,
    "rx_bytes": 240000,
    "tx_bytes": 180500,
    "drops": 0,
    "errors": 0
  }
]
```

An interface is considered operationally UP only when **both** `admin_state` and `oper_state` are `up`. Counters default to zero when omitted. IPv4 address and prefix are validated; connected network addresses are canonicalized (host bits are cleared).

### `static_routes.json`

A static route must have a `prefix` and exactly one of `next_hop_ip` or `egress_interface`:

```json
[
  {"prefix": "172.16.0.0/16", "next_hop_ip": "192.168.1.254", "preference": 10},
  {"prefix": "172.16.10.0/24", "egress_interface": "eth0", "preference": 20}
]
```

`preference` is optional and defaults to `1`; a lower value is preferred only when two matching routes have the **same prefix length**. Connected routes use preference `0` as a deterministic tie-breaker against an equal-length static route. This preference value never takes precedence over a longer prefix.

A next-hop static route is active only when its next-hop IP is covered by an active connected route. The egress interface is selected from the most-specific matching connected prefix. A static route that names an egress interface is active only if that interface exists and is UP. A route that is not currently usable remains in the configured list but is omitted from the active table and displayed with an explanatory reason. This allows it to become active again after an interface state change.

### `events.json`

Events are JSON objects with ISO-8601 timestamps. Replay sorts the list lexicographically by timestamp; use a consistent UTC timestamp format such as `2026-01-01T10:00:00Z`.

Supported event types:

```json
[
  {
    "timestamp": "2026-01-01T10:00:00Z",
    "type": "interface_state",
    "target": "eth1",
    "state_field": "oper_state",
    "old_state": "up",
    "new_state": "down"
  },
  {
    "timestamp": "2026-01-01T10:00:10Z",
    "type": "route_add",
    "route": {
      "prefix": "203.0.113.0/24",
      "egress_interface": "eth0",
      "preference": 5
    }
  },
  {
    "timestamp": "2026-01-01T10:00:20Z",
    "type": "route_remove",
    "target": "203.0.113.0/24"
  },
  {
    "timestamp": "2026-01-01T10:00:30Z",
    "type": "interface_stats",
    "target": "eth0",
    "stats": {"rx_packets": 1300, "tx_packets": 1050, "rx_bytes": 260000, "tx_bytes": 194000}
  }
]
```

For `interface_state`, `state_field` may be `admin_state` or `oper_state`; it defaults to `oper_state`. `old_state` is optional and is checked for a warning only. `route_remove` removes all configured static routes for the target prefix. A `route_add` event may put the route fields directly on the event object or inside a `route` object. `interface_stats` replaces only the counters included in its `stats` object (or included at event top level).

## 6. Routing and lookup logic

1. Derive one connected route for every interface whose admin and oper states are both UP.
2. Validate each configured static route against the current interfaces.
3. Activate next-hop routes only when the next hop is reachable through an UP connected network. Activate egress-interface routes only when that interface exists and is UP.
4. For a destination, collect active routes whose prefixes contain the destination.
5. Select the route with the greatest prefix length (longest-prefix match).
6. Only among routes with the same prefix length, choose the lowest preference value. If still tied, connected routes are preferred over static routes; remaining ties are deterministic.
7. If no active route matches, explain that no route exists and show any matching configured static route that is currently inactive.

The simulator checks prefix reachability only. It does not model ARP/neighbor discovery, link-layer resolution, MTU, ACLs, ECMP, packet forwarding, or dynamic routing protocols.

## 7. Tests

Run:

```bash
make test
```

The test script checks interface output, route installation, LPM before preference, equal-prefix preference tie-breaking, next-hop withdrawal on interface-down, event-driven route changes, and counter updates.

See [DESIGN.md](DESIGN.md) for architecture and assumptions, [AI_USAGE.md](AI_USAGE.md) for the AI-assisted development record, and [VALIDATION.md](VALIDATION.md) for the validation results and manual demo sequence.
