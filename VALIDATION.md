# Validation Notes

## Build environment and command

The project was compiled in the provided Linux environment with:

```bash
make
```

Compiler invocation:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic router_demo.cpp -o router_demo
```

No third-party library or elevated privilege is required.

## Automated validation

Run the full test suite from the project root:

```bash
make test
```

The script checks:

1. Interface status and packet/byte counters are printed.
2. Connected routes are derived from UP interfaces.
3. Static routes are installed when their next hop or egress interface is usable.
4. A `/24` with preference `20` beats a matching `/16` with preference `10` because prefix length is compared first.
5. Among identical `/24` prefixes, preference `5` beats preference `30`.
6. An interface-down event makes a next-hop static route inactive when the next hop is no longer reachable.
7. Removing a static route and adding another route update the active table.
8. Interface statistics events update the displayed counters.

## Suggested live demonstration

From the project directory, run the following commands in order:

```bash
make
./router_demo show-interfaces --input-dir ./sample
./router_demo show-routes --input-dir ./sample
./router_demo explain-lookup 172.16.10.5 --input-dir ./sample
./router_demo explain-lookup 172.16.20.5 --input-dir ./sample
./router_demo replay-events --input-dir ./sample --probe 172.16.10.5
make test
```

The critical explanation is the first lookup: `172.16.10.0/24` must win over `172.16.0.0/16`, regardless of the `/16` having a lower numeric preference. During event replay, `eth1` goes DOWN. The `192.168.1.0/24` connected route is removed, which makes next hop `192.168.1.254` unreachable and deactivates the `/16` static route. The later removal of the `/24` route means the probe for `172.16.10.5` fails, and the explanation identifies the inactive `/16` as the reason.

## Exit status

- `0`: command completed; a lookup found a route.
- `1`: command/configuration/input error.
- `2`: valid lookup command, but no active route matched the destination.
