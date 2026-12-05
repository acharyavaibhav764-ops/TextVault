# TextVault — DSA & OS Experiential Learning Report

## 1. Problem & Design
TextVault is a local C11/POSIX content-aware text versioning and deduplication repository. Instead of fixed-size splitting (which breaks deduplication on prefix insertions), it indexes eligible live chunks (`>= 32 B`) in a **sparse Aho-Corasick automaton**, selects a non-overlapping cover via a **monotonic-deque cost-aware Dynamic Programming** optimizer (`H = 48 B` header, `R = 4 B` reference), verifies exact byte equality via **OpenSSL SHA-256 + `memcmp`**, and persists immutable chunks and checksummed catalog events with `flock`, `pread`, and `fsync`.

## 2. DSA Component
- **Sparse Aho-Corasick (`dsa/aho_corasick.c`)**: Contiguous `AcNode` and `AcEdge` arrays with adjacency lists (avoiding 256-pointer nodes) and BFS-constructed failure/output links.
- **Cost-Aware DP (`dsa/optimizer.c`)**: Models each byte boundary as a vertex in an implicit DAG and minimizes `H + R + L` (new chunk) vs `R` (reused chunk) in $O(n + z)$ time using a monotonic `IdxDeque` over the `[i+1, min(i+MAX, n)]` window.
- **Separate-Chaining Hash Table (`dsa/hash_table.c`)**: Power-of-two buckets with 0.75 load-factor rehashing, supporting multiple candidates per `(digest, length)` for collision-safe `memcmp` verification.

## 3. OS Component
- **Reusable Pthread Worker Pool (`os/thread_pool.c`)**: Bounded circular `PtrRing` synchronized with `sem_t` (`empty`, `full`), `pthread_mutex_t` (`queue_lock`, `done_lock`), and `pthread_cond_t` (`done_cv`).
- **Parallel Stages (`os/parallel.c`)**: Regional AC scanning with start-ownership (`[owned_begin, owned_end)` + `M-1` right overlap) and batched SHA-256 + `pread` verification against immutable committed state. Single mutation owner resolves pending duplicates in order.
- **Persistence & Reclamation (`os/storage.c`, `os/catalog_log.c`)**: Advisory `flock(LOCK_EX | LOCK_NB)`, ordered `fsync` commit protocol, incomplete-tail truncation, and atomic `rename` compaction (`chunks.compact.tmp -> chunks.dat`).

## 4. Measured Benchmark Results (`make bench`, Ubuntu WSL)

### Storage Footprint (15 deterministic revisions, `L = 493,938 B`)
| Method | Unique Payload (`U`) | Disk Footprint (`D`) | Net Saving | Total Time |
|---|---:|---:|---:|---:|
| Full Copies | 493,938 B | 493,938 B | 0.0% | — |
| Fixed 256 B + SHA | 116,674 B | 148,115 B | 70.0% | 27.21 ms |
| Whitespace + SHA | 81,268 B | 105,881 B | 78.6% | 17.41 ms |
| AC + Greedy + SHA | 34,406 B | 50,375 B | 89.8% | 8.25 ms |
| AC + Cost DP + SHA | 34,406 B | 50,375 B | 89.8% | 16.68 ms |

### Worker Scaling (1 MiB shifted + doubled input, 5-trial median)
| Mode | Median Time | Speedup | Throughput |
|---|---:|---:|---:|
| Serial (direct) | 33.19 ms | 1.00x | 30.13 MiB/s |
| 1 worker | 29.04 ms | 1.14x | 34.43 MiB/s |
| 2 workers | 28.94 ms | 1.15x | 34.55 MiB/s |
| 4 workers | 24.46 ms | 1.36x | 40.88 MiB/s |
| 8 workers | 24.76 ms | 1.34x | 40.39 MiB/s |

**Observation (Amdahl's Law):** Parallel AC scanning scales up to 4 workers (1.36x), after which sequential DP, `catalog.dat` `fsync`, and memory bandwidth limit further speedup at 8 workers.

## 5. Known Limitations
- Bounded prototype caps (`TV_MAX_INPUT` = 4 MiB, `TV_MAX_INDEX_BYTES` = 4 MiB).
- Full AC rebuild on eligible-live membership changes rather than dynamic failure-link updates.
- Logical deletion does not securely erase old payload bytes until `reclaim` compaction runs.

