# TextVault Test Report

All tests are implemented in C under `tests/` and executed in Ubuntu WSL under three build configurations:
- Release (`-O2`): `make test`
- AddressSanitizer + UndefinedBehaviorSanitizer (`-fsanitize=address,undefined`): `make sanitize`
- ThreadSanitizer (`-fsanitize=thread`): `make tsan`

## Coverage Summary

| Suite | File | Verified Scenarios |
|---|---|---|
| Phase 0 Contracts | `tests/test_main.c` | Default bounds, record header sizes (`H=48`, `R=4`), status strings |
| DSA Primitives | `tests/test_dsa.c` | Checked vector growth, circular `PtrRing` & `IdxDeque` wraparound, deterministic whitespace chunker & fixed baseline, OpenSSL SHA-256 vectors (`""`, `"abc"`), separate-chaining hash table (forced bucket & full-digest collisions, resize, remove), `ChunkTable` refcounts & reclaimable stats, Aho-Corasick (`ushers` + 256B random binary dictionary vs naive oracle), monotonic-deque cost DP vs brute-force DP oracle (200 random trials + greedy counterexample + middle-fragment overhead) |
| Storage & Log | `tests/test_storage.c` | LE serialization, Section 6.4 two-chunk offsets (`64`, `114`, `124`), incomplete tail truncation & recovery on reopen, corrupt checksum fail-closed |
| Engine Lifecycle | `tests/test_engine.c` | Empty doc, duplicate name conflict, unchanged no-op, revert reuse, prefix-shift AC reuse, cross-document sharing, byte-for-byte restore across reopen |
| Concurrency | `tests/test_parallel.c` | Saturated ring (`120` tasks in capacity-8 ring), parallel AC vs serial equivalence across 2/4/8 workers and region sizes (`17`, `64`, `512`), simultaneous worker hash misses deduplicated by owner |
| Deletion & Recovery | `tests/test_recovery.c` | Shared-chunk preservation on delete, no ID reuse, `store_compact` reclamation, `fork()` child crash with orphan chunk + abandoned `chunks.compact.tmp`, truncated live chunk fail-closed |
| HTTP API | `curl` + `cmp` smoke test | `GET /api/stats`, `POST /api/documents`, `GET .../download` byte-exact `cmp`, `DELETE /api/documents/1`, `POST /api/reclaim` |

All suites compiled with `-Wall -Wextra -Wpedantic -Werror=implicit-function-declaration` and passed with 0 failures and 0 sanitizer errors.

