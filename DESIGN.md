# Design Notes — Virtual Router Simulator

## 1. Scope

This program models one IPv4 router in user space. It installs connected routes derived from interfaces and static routes loaded from JSON. It provides CLI commands for interface statistics, route display, destination lookup, lookup explanation, configuration validation, event replay, and event polling.

It is a control-plane simulator, not a packet-forwarding dataplane. It never changes the operating system's routes or sends packets.

## 2. Architecture

```mermaid
flowchart TD
    A[CLI command] --> B[Load input directory]
    B --> C[interfaces.json]
    B --> D[static_routes.json]
    B --> E[events.json when requested]
    C --> F[Router state model]
    D --> F
    F --> G[Derive UP connected routes]
    G --> H[Resolve static routes]
    H --> I[Active routing table + inactive reasons]
    I --> J[Show routes / lookup / explain-lookup]
    E --> K[Event processor]
    K --> F
    J --> L[Text output]
```

The implementation is intentionally organized in one source file (`router_demo.cpp`) to simplify compilation and review:

- **JSON input layer:** a small self-contained JSON parser and typed field readers.
- **IPv4 layer:** strict dotted-decimal parsing, CIDR validation, mask calculation, and network canonicalization.
- **Router model:** interface state, counters, configured static routes, active routes, and inactive-route reasons.
- **Route builder:** derives connected routes and resolves static-route dependencies.
- **Lookup engine:** finds matching routes and applies LPM followed by preference tie-breaking.
- **Event engine:** mutates interface state, configured static routes, and interface counters, then rebuilds the active table.
- **CLI layer:** parses commands/options and renders readable text.

## 3. Main data structures

| Structure | Purpose |
|---|---|
| `Interface` | Interface IPv4 address/prefix, admin/oper state, RX/TX counters, drops, and errors. |
| `Prefix` | Canonical IPv4 network address and prefix length, with a `contains()` operation. |
| `StaticRoute` | Configured prefix, next hop or egress interface, and preference. |
| `Route` | A usable connected or static route in the active table. |
| `InactiveRoute` | Configured static route prefix plus the reason it cannot currently be installed. |
| `Router` | Owns configuration/state and rebuilds the active routing table. |

## 4. Connected route derivation

An interface is eligible only if:

```text
admin_state == up AND oper_state == up
```

For an interface address such as `10.0.0.1/24`, the simulator applies the `/24` mask and derives `10.0.0.0/24`. An interface that is administratively or operationally DOWN contributes no connected route.

## 5. Static route activation

Exactly one forwarding method is required for each static route:

- **Next-hop route:** `next_hop_ip` must belong to at least one currently active connected prefix. If multiple connected prefixes contain it, the most-specific connected prefix selects the egress interface.
- **Egress-interface route:** the named interface must exist and be UP.

Unusable static routes are retained as configured state but omitted from the active route table. Their reasons are printed. The route builder runs after every event, so bringing an interface back UP can reactivate a configured next-hop route without reloading the process.

## 6. Longest-prefix match and preference

The route comparison order is:

1. Greater prefix length first.
2. Lower numeric preference only when prefix lengths are equal.
3. Connected before static only if both prefix length and preference are equal.
4. Stable deterministic ordering for any remaining tie.

The ordering is intentional. In the included sample:

- `172.16.0.0/16` has preference `10` and points to `192.168.1.254` through `eth1`.
- `172.16.10.0/24` has preference `20` and exits `eth0`.

For `172.16.10.5`, the `/24` wins because it is more specific. The `/16`'s lower preference must not override LPM.

## 7. Explain-lookup behavior

The command:

```bash
./router_demo explain-lookup 172.16.10.5 --input-dir ./sample
```

prints all active matching routes in winning order, the selected route, the prefix-length comparison, whether preference was needed, and the outgoing interface/next-hop behavior. If no active route matches, it reports failure and includes the reason for any configured-but-inactive route whose prefix would otherwise cover the destination.

## 8. Event model

The event processor supports:

- `interface_state`: changes `oper_state` by default, or `admin_state` when `state_field` says so.
- `route_add`: adds a configured static route.
- `route_remove`: removes configured static route(s) for a prefix.
- `interface_stats`: replaces the counter fields present in the event.

After a routing-relevant event, the simulator rebuilds connected routes and revalidates all static routes. This is how a next-hop static route becomes inactive when its only connected path goes DOWN.

`replay-events` sorts by ISO timestamp. `watch-events` polls the JSON file and processes newly appended entries. Watch mode assumes the file remains a valid JSON array and appended timestamps are in chronological order.

## 9. Assumptions and limitations

- IPv4 only; one virtual router and one routing table.
- The only route sources are connected and static.
- Lower preference numbers are more preferred, but preference is subordinate to prefix length.
- Connected routes have preference `0` for deterministic equal-prefix tie-breaking.
- A next hop is considered reachable if it falls within an UP connected prefix. No ARP/neighbor cache or link-layer validation is performed.
- Interface counters are file-provided snapshots. The lookup command does not pretend to transmit packets and therefore does not increment counters.
- Event counter values replace the specified fields; they are not deltas.
- Duplicate static prefixes are allowed so that equal-prefix preferences can be demonstrated. A `route_remove` for that prefix removes all such static entries.
- This small JSON parser is purpose-built for the project's files. It handles normal JSON objects, arrays, strings, escapes, booleans, nulls, and numbers, but it is not intended as a general-purpose replacement for a mature JSON library.
- No ECMP, dynamic routing, default-route generation, packet forwarding, ARP, ACLs, NAT, IPv6, or kernel integration.
