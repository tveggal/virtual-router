# AI Usage Record

## 1. How AI was used

AI assistance was used as an engineering aid to translate the assignment handout into a small design, generate a C++17 implementation, prepare sample JSON inputs, create CLI documentation, and identify validation cases.

The prompt themes used were:

1. Read the take-home assignment and identify the required router behavior, deliverables, assumptions, and bonus event features.
2. Implement a single-source-file C++17 command-line simulator with local `interfaces.json` and `static_routes.json` inputs.
3. Avoid an external JSON header/library because a previous generated `json.hpp`-based attempt caused build friction; keep the solution buildable with a standard C++17 compiler.
4. Add connected/static route construction, interface statistics, LPM lookup, explainable decisions, file-based event replay, and polling watch mode.
5. Create a README, design explanation, AI-use record, sample inputs, and repeatable tests.

This file summarizes the prompt intent rather than claiming to be a verbatim chat transcript.

## 2. Important correctness risks reviewed and corrected

### A. Longest-prefix match must come before preference

A common implementation mistake is to sort routes by preference first. That is incorrect for this assignment. The route comparator in `router_demo.cpp` sorts by prefix length descending first, then preference ascending only for equal prefix lengths. The sample deliberately creates a `/16` route with preference `10` and a more-specific `/24` route with preference `20`. The `/24` must win for `172.16.10.5`.

### B. Interface state has two parts

Treating only administrative state or only operational state as sufficient would incorrectly leave connected routes installed. The implementation considers an interface UP only when both `admin_state` and `oper_state` are UP.

### C. Static next-hop reachability changes over time

It is not enough to validate a static next hop only once at startup. When the connected interface goes DOWN, the static route must stop being active. The implementation rebuilds the table after each event and checks the next hop against the currently active connected routes. The configured static route remains present but is reported as inactive, allowing it to reactivate if reachability returns.

### D. Direct egress and next-hop routes are different

The input format supports either `next_hop_ip` or `egress_interface`, not both. A next-hop route is resolved through a connected network; a direct-egress route requires the named interface to exist and be UP. The parser rejects configurations that specify both or neither.

### E. Dependency/build risk

An earlier approach using a separately downloaded `json.hpp` header caused compilation issues. This solution removes that external dependency and includes a small JSON parser in the same source file. This simplifies the build, although a hand-written parser has a narrower intended scope than a widely used JSON library and is documented as such.

### F. Statistics are snapshots, not real packet activity

The assignment does not require real packet forwarding. The solution displays counters loaded from JSON and allows `interface_stats` events to replace specified values. It does not increment counters merely because a lookup command was run; doing so would imply packet activity that did not occur.

## 3. Validation performed

The implementation was compiled with:

```bash
make
```

using C++17 and warning flags. The following manual scenarios were run during development:

- `show-routes` derived `10.0.0.0/24` and `192.168.1.0/24` from the sample interfaces and activated the two sample static routes.
- `explain-lookup 172.16.10.5` selected `172.16.10.0/24` over `172.16.0.0/16`, even though the `/16` has the lower numeric preference.
- Event replay changed `eth1` operational state to DOWN, removed its connected route, and reported `172.16.0.0/16` inactive because next hop `192.168.1.254` was no longer reachable.
- After the sample route-removal event, the probe for `172.16.10.5` failed and explained that the only covering configured `/16` route was inactive.
- The route-add and interface-counter events were applied and visible in the final state.

The automated checks are run with:

```bash
make test
```

The test script is included at `tests/run_tests.sh` and can be rerun after changes.

## 4. What still needs human review

- Review that the assumptions about preference direction and connected-route tie-breaking match the evaluator's expectations; they are documented and isolated in the route comparator.
- Review the purpose-built JSON parser if the input schema is expanded. For a production application, replacing it with a maintained JSON library would generally be preferable.
- Test on the exact GCC/Clang version and hosted coding environment used for the demonstration.
- Review all CLI outputs and sample assumptions before submission; this is a simulator, not a production router.

## 5. Engineering lesson

AI-generated code should be treated as a draft. The most important review points for this problem are route-selection ordering, route validity after interface changes, explicit distinction between configured and active routes, malformed input handling, and reproducible tests. The final implementation and validation results should be reviewed and understood by the candidate before explaining or submitting them.
