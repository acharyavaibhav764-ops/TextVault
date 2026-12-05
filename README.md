# TextVault

**Content-aware text deduplication and chunk-mapping engine in C11/POSIX**, paired with a Neo-Brutalist web dashboard for visualizing how documents map to deduplicated physical chunks.

## Highlights

- **Sparse Aho-Corasick Multi-Pattern Matching (`dsa/aho_corasick.c`)**: Indexes all live unique chunks (`>= 32 B`) in contiguous `AcNode` / `AcEdge` arrays with BFS-built failure and output links to rediscover reused text at any byte offset (even after prefix insertions or section reordering).
- **Cost-Aware Dynamic Programming (`dsa/optimizer.c`)**: Monotonic-deque $O(n + z)$ shortest-path optimizer minimizing estimated on-disk bytes (`H = 48 B` chunk header, `R = 4 B` reference), avoiding wasteful fragmentation.
- **Exact Byte-Level Deduplication (`dsa/sha256.c`, `dsa/hash_table.c`)**: OpenSSL EVP SHA-256 with a custom separate-chaining hash table and `memcmp` byte verification.
- **Persistent POSIX Storage (`os/storage.c`, `os/catalog_log.c`)**: Append-only framed `chunks.dat` and SHA-256-checksummed `catalog.dat` with advisory `flock`, positional `pread`, `fsync` commit ordering, incomplete-tail recovery, and atomic `rename` compaction.
- **Reusable Pthread Worker Pool (`os/thread_pool.c`, `os/parallel.c`)**: Bounded circular queue synchronized with POSIX semaphores, mutexes, and condition variables for parallel regional Aho-Corasick scanning and batched SHA-256 verification.
- **Loopback Web Server & UI (`frontend/`)**: Embedded `libmicrohttpd` + `cJSON` server serving a clean two-tab interface (**Documents & Map** + **All Chunks**) with interactive SVG chunk mapping and live chunk byte previews.

## Repository Layout

```text
TextVault/
├── config.h, types.h       # Bounds, record sizes, status codes, core types
├── engine.c / engine.h     # Mutation/read orchestration, locking, queries
├── main.c                  # CLI & HTTP server entrypoint
├── dsa/                    # Pure C data structures & algorithms
├── os/                     # POSIX I/O, storage, catalog log, Pthreads pool
├── frontend/               # libmicrohttpd server + HTML/CSS/JS UI
├── samples/                # Sample text files for testing & demos
├── tests/                  # Unit, concurrency, and fork() crash recovery tests
├── bench/                  # Deterministic dataset generator & benchmarks
└── docs/                   # Architecture, file format, API, and test reports
```

## Build & Run (Linux / Ubuntu WSL)

Install dependencies on Ubuntu/Debian:

```bash
sudo apt update
sudo apt install build-essential pkg-config libssl-dev libmicrohttpd-dev libcjson-dev
```

Build and run tests:

```bash
make
make test        # Release tests
make sanitize    # AddressSanitizer + UndefinedBehaviorSanitizer
make tsan        # ThreadSanitizer
make bench       # Storage & worker scaling benchmarks -> results/
```

Start the local web dashboard (recommended to store `repo` on the Linux filesystem in WSL):

```bash
./build/release/textvault --repo ~/tv_repo init
./build/release/textvault --repo ~/tv_repo --workers 4 serve --port 8080
```

Then open `http://127.0.0.1:8080` in your browser and try uploading files from `samples/`.

## CLI Usage

```bash
./build/release/textvault --repo ~/tv_repo create notes.txt ./samples/os_notes_v1.txt
./build/release/textvault --repo ~/tv_repo list
./build/release/textvault --repo ~/tv_repo restore 1 1 ./restored.txt
./build/release/textvault --repo ~/tv_repo verify
./build/release/textvault --repo ~/tv_repo stats
./build/release/textvault --repo ~/tv_repo delete 1 --yes
./build/release/textvault --repo ~/tv_repo reclaim --yes
```

## Measured Benchmarks (Ubuntu WSL)

- **15-revision text workload (`L = 493,938 B`)**:
  - `fixed_256`: `148,115 B` disk (`70.0%` net saving)
  - `whitespace`: `105,881 B` disk (`78.6%` net saving)
  - `ac_cost_dp`: `50,375 B` disk (`89.8%` net saving)
- **Worker scaling (`1 MiB` shifted + doubled input, 5-trial median)**: `1.36x` speedup at 4 workers (`40.88 MiB/s`), bounded by sequential DP and `fsync` (Amdahl's law).

See [docs/EL_REPORT.md](docs/EL_REPORT.md) and [docs/TEST_REPORT.md](docs/TEST_REPORT.md) for full details.
