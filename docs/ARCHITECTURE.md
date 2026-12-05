# TextVault Architecture

TextVault separates **DSA** (`dsa/`), **OS/Systems** (`os/`), **Integration** (`engine.c`), and **Presentation** (`frontend/`).

## Module Boundaries

- `dsa/`: Pure in-memory algorithms and data structures (`vector`, `queue`, `chunker`, `aho_corasick`, `optimizer`, `sha256`, `hash_table`, `chunk_table`, `catalog`). Zero file descriptors, locks, or Pthreads.
- `os/`: POSIX file I/O (`binary_io`, `input`), persistent chunk store and compaction (`storage`), checksummed event log (`catalog_log`), Pthread worker pool (`thread_pool`), parallel AC/hash orchestration (`parallel`), and monotonic timing (`metrics`).
- `engine.c`: Coordinates the import/restore/delete/reclaim/verify flows, enforces caps (`config.h`), and manages `mutation_lock`, `repo_lock` (rwlock), and `status_lock`.
- `frontend/`: Loopback `libmicrohttpd` + `cJSON` REST adapter (`server.c`) and static HTML/CSS/vanilla JS dashboard (`index.html`, `style.css`, `app.js`).

## Concurrency & Ownership

1. `mutation_lock` (mutex): serializes `create`, `add-version`, `delete`, and `reclaim`. Concurrent mutations receive `TV_ERR_BUSY` (HTTP 409).
2. `repo_lock` (rwlock): shared read lock for queries and `restore` (`pread` is position-independent); exclusive write lock only during durable disk appends/syncs and pointer swaps.
3. Worker pool (`ThreadPool`): workers read only the immutable input buffer, immutable `Automaton`, and committed `HashTable` during parallel AC matching and batched SHA-256 verification. All workers finish before any repository mutation begins.

