# TextVault
## Complete implementation plan: content-aware text versioning and deduplication in C

**Scope:** Third-semester combined Data Structures (DSA) and Operating Systems (OS) experiential learning project.  
**Implementation:** C11 and POSIX on Linux / Ubuntu WSL; HTML, CSS and vanilla JavaScript for the browser interface.  
**Status:** Design and implementation contract, not an already implemented or benchmarked system.

This document is the source of truth for building the project. The last section is an ordered implementation roadmap. The earlier sections explain the architecture, algorithms, file format, APIs, edge cases and design rationale needed to execute that roadmap. Code snippets are deliberately short, illustrative C building blocks; they are not a complete compilable program.

## Contents

1. Problem statement, goals and scope
2. Content model and version semantics
3. Initial chunking and repository-aware chunking
4. Aho-Corasick multi-pattern matching
5. Dynamic programming and storage-cost optimization
6. Persistent storage, binary records and recovery
7. SHA-256 and exact duplicate detection
8. Version catalog, queries, deletion and compaction
9. OS architecture: Pthreads, queues, synchronization and I/O
10. Frontend and HTTP API
11. Exact repository structure and module contracts
12. Complete import/restore/delete flows, coding and build rules
13. Evaluation, testing, research grounding and EL deliverables
14. Phase-by-phase implementation plan (final section)

---

# 1. Problem statement, goals and scope

## 1.1 Problem statement

A text repository that preserves multiple revisions often stores the same material repeatedly. Fixed-size splitting can also miss unchanged material after an insertion shifts subsequent boundaries. Independently splitting every revision does not exploit what the repository already knows about its content.

Build a local C-based text repository that discovers previously stored text chunks **anywhere in an incoming document**, selects a non-overlapping combination using a storage-cost model, stores only new unique chunks, and records each document version as ordered chunk references. Use a shared read-only multi-pattern search index, Pthreads, bounded work queues and synchronized persistent updates to process files efficiently on multiple cores. Provide a browser dashboard that visualizes the mapping, version history, storage savings and measured performance.

The central design is:

> Aho-Corasick discovers what can be reused. Dynamic programming chooses what should be reused. SHA-256 plus exact byte verification prevents duplicate storage. A persistent content store and ordered manifests make every retained revision independently restorable. POSIX threads and file operations implement the systems component.

## 1.2 Why this matters

- File backups and version histories contain repeated text, especially after incremental edits.
- Documents from different sources may share common sections and boilerplate.
- Document ingestion pipelines, including those used by RAG, benefit from stable content identities, change detection and provenance. This project could expose reusable content and version information to such a pipeline.
- Parallel pattern matching and hashing are genuine computational workloads, not simulated threads.

This is **not** a complete RAG system. Storage chunks are not necessarily good semantic retrieval chunks. Embedding reuse also requires the exact embedding input, model and preprocessing configuration to match. There is no LLM, embedding model, vector database or PDF parser in the core project.

## 1.3 Frozen decisions

| Area | Selected method |
|---|---|
| Input | Plain text files, preserving exact bytes (ASCII/UTF-8 text intended) |
| Initial/new-content fallback chunker | Deterministic size-bounded, whitespace-aware splitting |
| Repository-aware matching | Sparse Aho-Corasick over all eligible live unique chunks |
| Match selection | Greedy baseline; storage-cost dynamic programming final |
| Exact duplicate detection | SHA-256 using OpenSSL EVP; custom separate-chaining hash table; byte comparison |
| Storage | Append-only framed binary chunk file; append-only binary catalog event log |
| Chunk reference | Stable 32-bit chunk ID, resolved to a 64-bit payload offset |
| Version history | Dynamic arrays; no skip list |
| Deletion | Delete an entire logical document and all its versions; reference counting; explicit compaction |
| Threading | Configurable reusable Pthread worker pool, shared immutable index, one mutation owner |
| Frontend | HTML/CSS/vanilla JS; C HTTP adapter using libmicrohttpd and cJSON |
| Runtime environment | Local Linux / WSL, repository on the Linux filesystem, single process owns repository |

## 1.4 Explicitly excluded from core

No FastCDC, rolling-hash second matcher, suffix tree, suffix automaton, semantic matching, delta compression, skip list, database dependency, branching/merging like Git, automatic folder watching, or distributed storage. No compression library is needed. No arbitrary PDF or DOCX parsing. No authentication/multi-user hosting.

A memory-mapped input experiment, an application LRU chunk cache, and full-text keyword search are optional after the core passes. Do not make these prerequisites for the EL demo. The advanced DSA contribution is Aho-Corasick and cost-aware selection; do not add structures only to increase the count.

## 1.5 Default configuration

Define all limits once in `config.h`. The numbers below are **starting values**, not experimentally established optima. Change them through an explicit configuration or benchmark mode, not magic numbers scattered across files.

| Constant | Default | Meaning |
|---|---:|---|
| `TV_MIN_PREFERRED` | 128 B | Preferred lower bound for ordinary initial cuts |
| `TV_TARGET_CHUNK` | 256 B | Target for initial splitting |
| `TV_MAX_CHUNK` | 512 B | Hard physical chunk-length limit |
| `TV_MIN_PATTERN` | 32 B | Minimum length admitted to AC |
| `TV_MAX_INPUT` | 4 MiB | Maximum bytes per input version |
| `TV_MAX_INDEX_BYTES` | 4 MiB | Maximum sum of eligible unique payload bytes in AC |
| `TV_MAX_MATCHES` | 1,000,000 | Maximum reported matches per import |
| `TV_MAX_CHUNK_ID` | 1,000,000 | Bounds the ID-indexed metadata array, including holes |
| `TV_MAX_DOC_ID` | 100,000 | Bounds document ID slots, including tombstones |
| `TV_MAX_VERSIONS` | 1,000 | Versions per document |
| `TV_MAX_TOTAL_REFS` | 2,000,000 | Active retained manifest occurrences repository-wide |
| `TV_MAX_CATALOG_BYTES` | 128 MiB | Prevent unbounded journal growth in the prototype |
| `TV_MAX_NAME` | 128 B | UTF-8 filename/display-name limit |
| `TV_WORKERS` | 4 | Default worker count; allow 1, 2, 4, 8 |
| `TV_QUEUE_CAPACITY` | 32 | Maximum pending tasks |
| `TV_MATCH_REGION` | 256 KiB | Owned search region; add overlap as needed |
| `TV_HASH_BATCH` | 128 chunks | Amortize queue overhead |
| `TV_PORT` | 8080 | Local web interface port |

Reject a request that exceeds a cap with an actionable error and no newly committed version. Do not silently drop matches, truncate input or ignore eligible chunks to make a benchmark look successful. The repository-wide index makes the system a bounded educational prototype rather than an unlimited-scale backup engine. Explicitly measure index growth. The catalog and ID limits also apply after deletion; restarting with a new repository is an acceptable EL-scale reset.

---

# 2. Content model and version semantics

## 2.1 Four separate identities

| Object | Meaning | Example |
|---|---|---|
| Document | Logical identity with a display name | Document 7, `OS_Notes.txt` |
| Version | Immutable ordered snapshot of one document | (7, 3) |
| Chunk | Unique sequence of original bytes | Chunk 42 |
| Physical location | Where bytes currently reside in `chunks.dat` | Offset 8192, length 180 |

Do not confuse a document name with its content identity. Two different documents can contain exactly the same bytes and still have independent histories.

A C pointer is a process-local virtual address. It cannot be written to disk and meaningfully dereferenced after a restart. Store stable numeric IDs and byte offsets instead. Compaction may change an offset, but never the ID of a surviving chunk.

## 2.2 Example: versioning

The following examples use tiny patterns for teaching. Production matching normally excludes chunks shorter than 32 bytes. Newlines are omitted in this diagram only; the real repository preserves every byte, including separators.

```text
Unique chunks:     C1 = Introduction
                   C2 = Old rules
                   C3 = Contact details
                   C4 = Updated rules

Document 1, V1 -> [C1, C2, C3]
Document 1, V2 -> [C1, C4, C3]
Document 2, V1 -> [C3, C1]
```

There are four physical payloads and eight logical references. Reconstruct a version by concatenating its referenced payloads in manifest order. A repeated chunk ID in one manifest represents a repeated occurrence; it must not be collapsed.

## 2.3 Version rules

| Situation | Behavior |
|---|---|
| New document | Allocate a new document ID and commit version 1 |
| Same document, new content | Create next sequential version |
| Unchanged latest content | Whole-file SHA-256 candidate check + exact streamed byte comparison; return `unchanged`, no revision |
| Same content in another document | Separate document, shared chunk IDs where found |
| Revert A -> B -> A | New revision 3, which may reuse A's chunks |
| Restore a past revision | Return exact bytes; does not change the latest revision |
| Make old content current | Reimport restored bytes as a new version (no rewrite of history) |
| Empty document | Valid zero-chunk manifest with SHA-256 of empty input |
| Duplicate active name | Reject creation; user may add a revision or choose another name |
| Delete | All versions removed from visible catalog; see Section 8 |

Names are case-sensitive and unique among active documents. New versions use the explicit numeric document ID, not a name guess. Deleted names may be reused with a fresh ID. No ID is reassigned after a completed record has made it persistent. No individual-version deletion in core; version array index `version_no - 1` remains valid.

## 2.4 Fundamental in-memory types

Use fixed-width integer types where sizes matter and `size_t` for allocations. `0` is reserved as an invalid document/chunk ID. The structs are **in-memory only**, not disk formats.

```c
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef uint32_t ChunkId;
typedef uint32_t DocumentId;

typedef struct {
    uint64_t offset;
    uint64_t refs;
    uint32_t length;
    uint8_t digest[32];
    bool present;
} ChunkMeta;

typedef struct {
    uint32_t start;
    uint32_t length;
    ChunkId chunk_id;       /* 0 means new bytes */
} Span;

typedef struct {
    uint32_t number;
    uint64_t timestamp;
    uint64_t byte_length;
    uint8_t digest[32];
    uint32_t count;
    ChunkId *chunks;
} Version;

typedef struct {
    DocumentId id;
    char *name;
    bool active;
    Version *versions;
    size_t version_count;
    size_t version_capacity;
} Document;
```

`ChunkMeta` is stored in a growable array indexed by `ChunkId`; holes are represented by `present == false`. A version owns its `chunks` array. The document owns its name and version array. On deletion, free the active document's version/name storage after the durable tombstone and update counts. The ID slot remains inactive. Grow arrays with checked `realloc`; do not retain an element pointer across growth.

## 2.5 Core invariants

1. All visible versions reconstruct exactly, including blank lines, spaces, trailing newlines and case.
2. Each manifest consists of ordered, non-overlapping spans covering the entire input exactly once. No zero-length chunk.
3. Every active manifest ID resolves to a present chunk record of the correct length and digest.
4. A physical chunk has only one canonical ID for its exact bytes within the current physical store. Complete orphan records may remain after interrupted imports, but they participate in exact deduplication and must not duplicate an existing physical payload. Recovery rejects duplicate-record corruption.
5. `refs` equals the total number of occurrences in all active documents' retained versions, not just the count of distinct documents.
6. Only live chunks (`refs > 0`) that meet `TV_MIN_PATTERN` are indexed by AC.
7. The exact-lookup hash table contains all present physical chunks, including zero-reference records awaiting reclamation. Such a record can be revived if identical bytes are explicitly uploaded again; deleted documents are never revived.
8. All persistent writes and published metadata changes belong to one mutation owner at a time. No half-committed version is visible.

---

# 3. Initial chunking and repository-aware chunking

## 3.1 Why we chose this design

Fixed-size chunking can turn a single inserted byte into a sequence of new blocks. Traditional content-defined chunking uses content-dependent boundaries to reduce that problem. Our design instead searches known patterns at all positions. It can rediscover an existing chunk even if its new offset is entirely different.

Example: old chunks `ABCD`, `EFGH`, `IJKL`; new input `XABCDEFGHIJKL`. A fixed four-byte split gives `XABC | DEFG | HIJK | L`. Repository matching can find `X | ABCD | EFGH | IJKL`. The pattern selection stage determines whether this is worthwhile given record overhead. No rolling-hash algorithm is necessary in this project.

The approach does not find arbitrary substrings *inside* a stored pattern. If the repository contains only `i love football`, AC cannot reuse `love foot` alone when the new text is `am love foot ball`. That would require a different substring index or slice references. Do not claim otherwise.

## 3.2 First import: a simple deterministic chunker

`dsa/chunker.c` should implement the following rule using byte offsets:

1. Start at `start = 0`; empty input produces no spans.
2. If remaining bytes are at most `TV_MAX_CHUNK`, emit the whole tail and finish.
3. Otherwise, set preferred cut to `start + TV_TARGET_CHUNK`.
4. Look backwards from the preferred cut to `start + TV_MIN_PREFERRED` for a boundary immediately **after** ASCII whitespace (`' '`, `'\t'`, `'\r'`, `'\n'`, `'\f'`, `'\v'`). Prefer the closest boundary at or before target.
5. If none exists, look forward through `start + TV_MAX_CHUNK` for the first whitespace boundary. If still none, cut at the maximum.
6. Emit `[start, end)` and set `start = end`.

This is deterministic and preserves separators by including them in the span. No trimming, lowercasing, newline conversion, insertion or normalization of payloads. UTF-8 bytes may be split in the fallback; the concatenation is still exact. Render chunk previews as escaped/decoded text without changing stored bytes. It is not required that each separate chunk be valid UTF-8.

```c
static bool ascii_space(uint8_t c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' ||
           c == '\f' || c == '\v';
}
```

Use a dynamic vector of `Span` records with `chunk_id = 0`. Chunk creation is only a plan here; no hashing or disk I/O in the chunker. Time O(n), excluding output allocation. Test that all emitted lengths are 1..512 and the spans exactly cover the input. A final short span is legal.

## 3.3 Subsequent imports: match first, split second

When there are eligible live patterns:

1. Scan the incoming byte buffer directly with the current AC index. Do not split it first.
2. Record all candidate occurrences `(start, length, chunk_id)`.
3. Choose a cost-minimizing coverage of the entire input with existing chunks and new spans, using Section 5.
4. SHA-256 and exact-deduplicate all selected new spans against the physical store and against earlier pending spans in the same import.
5. Commit ordered IDs and update the eligible live index.

If there are no patterns or no matches, use the initial whitespace-aware chunker. If DP is used, it chooses the boundaries of unmatched spans directly (all lengths 1..512 are permitted), so **do not chunk those spans again**. This is a deliberate refinement of the earlier informal plan: a second splitting pass could invalidate the optimizer's cost calculation. Whitespace-aware splitting is the bootstrap/fallback only; in the matching path storage cost takes precedence.

## 3.4 Three independent size rules

| Rule | Value | Why |
|---|---:|---|
| Preferred minimum cut | 128 B | Avoid excessively small bootstrap chunks |
| Minimum AC pattern | 32 B | Avoid an automaton full of tiny patterns with many matches |
| Minimum stored payload | 1 B | Preserve tiny unmatched fragments exactly |

Example: if `i am a student` is an eligible stored chunk and ` in rv` is appended, AC finds the original 14 bytes. DP may choose `[old_id, new_6_byte_id]` instead of storing the entire 20 bytes. With one new record in both alternatives, the split saves 10 bytes at 4 bytes/reference. But under default pattern threshold 32, the 14-byte example is **not** in AC, so this specific tiny example would fall back to initial splitting unless a different eligible pattern exists. Set a lower threshold in teaching tests, not the default repository. A short fragment may be physically stored and still be excluded from AC. The SHA table includes it.

---

# 4. Aho-Corasick multi-pattern matching (main advanced DSA)

## 4.1 What the algorithm does

The patterns are the byte contents of all distinct live chunks whose lengths are at least `TV_MIN_PATTERN`. The incoming document is the search text. AC finds all occurrences, including overlaps and patterns beginning anywhere in the input.

It combines:

- A trie to share prefixes of stored patterns.
- Failure links to continue matching a suffix that is also a trie prefix, without rereading text.
- Terminal/output links to report a pattern and any shorter patterns ending at the same byte.
- BFS using a custom queue to build failure and output links in increasing depth.

Example patterns `he`, `she`, `his`, `hers`; text `ushers`. It reports `she` at [1,4), `he` at [2,4), `hers` at [2,6). `she` has a failure link to `he`; when the next character `r` arrives, we can follow that link and continue along `her`, then `hers`. AC reports candidates, not final chunk decisions.

## 4.2 Sparse memory representation

Do not allocate 256 pointers per node. On a typical 64-bit machine that would require 2,048 bytes per node just for the child array. Instead store all nodes and edges in contiguous growable arrays; use integer indexes and adjacency chains.

```c
typedef struct {
    int32_t first_edge;
    int32_t failure;
    int32_t output;
    ChunkId terminal_id;
    uint32_t terminal_length;
} AcNode;

typedef struct {
    int32_t child;
    int32_t next;
    uint8_t byte;
} AcEdge;

typedef struct {
    AcNode *nodes;
    AcEdge *edges;
    size_t node_count, node_capacity;
    size_t edge_count, edge_capacity;
    uint32_t max_pattern_length;
} Automaton;

typedef struct {
    uint32_t start;
    uint32_t length;
    ChunkId id;
} Match;
```

State 0 is the root. Missing edge and missing output link are -1. Root failure is 0, terminal ID 0 means no terminal pattern. Store one terminal ID per pattern because exact duplicate chunks share an ID. Each terminal stores length so workers do not need to consult mutable metadata during matching. The edge chain stores only actual children; use `uint8_t` to avoid signed-char array bugs.

A helper walks edges to find a child:

```c
static int32_t child_of(const Automaton *ac, int32_t state, uint8_t byte)
{
    for (int32_t e = ac->nodes[state].first_edge; e != -1;
         e = ac->edges[e].next) {
        if (ac->edges[e].byte == byte)
            return ac->edges[e].child;
    }
    return -1;
}
```

Optional improvement if profiling identifies the root as hot: a fixed 256-entry root transition cache. Do not add a dense table at every node.

## 4.3 Construction

1. Initialize the root with no children, failure 0 and output -1.
2. For each eligible chunk in ascending ID order, read its exact bytes; walk existing edges, creating missing states/edges. At the final state set terminal ID and length.
3. Use BFS: set each root child's failure to root and output to -1; enqueue it.
4. Dequeue parent `v`. For each outgoing `(byte, u)` find a valid transition for the same byte starting from `failure[v]`, falling back through already-built failure links. If none exists at root, use root.
5. Set `failure[u]` to that state. Set `output[u]` to its failure state if terminal, otherwise to the failure state's output link. Enqueue `u`.
6. Record maximum pattern length. Validate output/failure links always point to a shallower state (except root's self-link). No empty patterns.

Conceptual BFS inner step:

```c
int32_t f = ac->nodes[v].failure;
int32_t t = child_of(ac, f, byte);
while (f != 0 && t == -1) {
    f = ac->nodes[f].failure;
    t = child_of(ac, f, byte);
}
f = (t == -1) ? 0 : t;
ac->nodes[u].failure = f;
ac->nodes[u].output = ac->nodes[f].terminal_id
    ? f : ac->nodes[f].output;
```

The snippet is for children of non-root states; handle root children separately to avoid a self-failure link. Use the queue module in Section 11. Do not copy all inherited output IDs into every node; the output chain is smaller and lets the scan enumerate only actual matches.

## 4.4 Search

For a search region, start at root and process every byte in order. At each byte, follow an edge if possible; otherwise follow failure links until the edge exists or root is reached. After transitioning, report the terminal of the current node, then each terminal reachable via output links.

```c
int32_t state = 0;
for (size_t pos = begin; pos < scan_end; ++pos) {
    uint8_t c = data[pos];
    int32_t next = child_of(ac, state, c);
    while (state != 0 && next == -1) {
        state = ac->nodes[state].failure;
        next = child_of(ac, state, c);
    }
    state = (next == -1) ? 0 : next;
    /* Emit current terminal and follow output links. */
}
```

For terminal length `L`, `start = pos + 1 - L`. Accept the result only if `owned_begin <= start && start < owned_end`; see Section 9. For serial search the owned region is the entire input. AC matching is byte-exact, so no extra verification of a match is needed if the index is built from verified immutable chunks. No case folding or fuzzy matches.

The engine groups match results by starting byte using an array `head[n]` initialized to -1 and a `next[z]` array that links match indexes. This is O(n+z), avoids sorting, and supports DP. Use deterministic tie-breaking rather than depending on nondeterministic worker completion order.

## 4.5 Complexity and practical limitations

Let `n` be incoming bytes, `P` the total bytes of eligible unique patterns, `S` the number of trie states, `z` the reported matches, and `d` the number of outgoing edges checked for a transition (at most 256).

- `S <= P+1`; at most `S-1` trie edges. Memory O(S) for the sparse automaton and BFS queue.
- Standard AC search is O(n+z) with efficient transition lookup. Sparse linear child scans add a degree-dependent constant (bounded byte alphabet); failure transitions are amortized across the scan. Report actual construction and search costs, not an unconditional speed guarantee for every representation.
- Build cost depends on sparse transition/failure construction; trie insertion scans outgoing edges and failure construction may follow several links. Measure rebuild separately. Do not promise that this simple implementation achieves the optimal preprocessing bound of the original algorithm under all dictionary configurations.
- Rebuilding the whole automaton after each change can dominate ingestion as unique content grows. A highly repetitive input can produce many output matches. Enforce both index and match caps. If a cap is exceeded, return a limit error without publishing a new version.
- At 4 MiB of eligible pattern bytes, the worst-case state count is about 4.19 million. With typical 20-byte nodes, 12-byte edges, and a 4-byte BFS index, the raw arrays could approach 144 MiB before capacity slack; measure `sizeof` and allocated capacity on the actual build. Two indexes during a rebuild can temporarily increase the peak. This is a real trade-off; adjust limits downward for low-memory machines.

## 4.6 Scaling across versions and documents

The index contains each eligible **unique** chunk once, regardless of its number of logical references. Example with tiny teaching chunks:

```text
V1 = [C1, C2, C3]     live patterns = C1, C2, C3
V2 = [C1, C2, C3, C4] live patterns = C1, C2, C3, C4
V3 = [C1, C5, C3, C4] live patterns = C1, C2, C3, C4, C5
V4 = [C1, C2, C3, C4] live patterns unchanged; no rebuild
```

A chunk removed from the newest version remains live if any older retained version or another document references it. Thus reversions and cross-document sharing work. Rebuild the index only when membership of the eligible-live set changes (new eligible chunk, revival, or zero-reference deletion). Start with a full rebuild, not dynamic failure-link updates. Multiple batch automatons or dynamically maintained AC are explicitly deferred. If no membership changes, retain the same index.

For safe publication, construct a candidate automaton using the future eligible set before the durable catalog commit when the set will change. Old and candidate indexes coexist temporarily. If allocation or construction fails, abort before writing the new version. Swap the immutable index only after the commit, while no worker is using the old index. Deletion follows the same principle. Compaction alone does not change eligible patterns and need not rebuild AC because terminal IDs and content remain unchanged.

---

# 5. Dynamic programming and storage-cost optimization

## 5.1 Why greedy is not always correct

Assume existing chunks `ABCD`, `ABC` and `DEFG` and input `ABCDEFG`. Greedy longest-at-current-position chooses `ABCD`, leaving `EFG` new. Choosing `ABC` followed by `DEFG` reuses all seven bytes. AC discovers both options; it does not resolve the overlap.

These toy matches ignore the production minimum length. Use them to test the selection logic, not to estimate real compression ratios.

## 5.2 Understand the simple DP first

Let `dp[i]` be the maximum reusable bytes from position `i` to the end. Initialize `dp[n] = 0` and iterate backward. At each position, either skip one byte (new data) or take a match of length `L`, jumping to `i+L`. Choose the largest result. Save the chosen action in another array so that we can later walk forward to recover the representation.

| i | Remaining input | dp[i] |
|---:|---|---:|
| 7 | empty | 0 |
| 6 | G | 0 |
| 5 | FG | 0 |
| 4 | EFG | 0 |
| 3 | DEFG | 4 |
| 2 | CDEFG | 4 |
| 1 | BCDEFG | 4 |
| 0 | ABCDEFG | 7 |

At `i=0`, `ABCD` gives `4+dp[4]=4`, while `ABC` gives `3+dp[3]=7`. The final answer depends on the best future decision, not just the longest current match. Group adjacent skipped bytes when reconstructing this educational baseline. It does not account for metadata, so it is not the final optimizer.

## 5.3 Actual cost model

The final optimizer minimizes estimated **additional on-disk bytes**, not just reused payload. Use the exact incremental record sizes specified in Section 6:

- `R = 4`: one manifest chunk ID.
- `H = 48`: one chunk record header.
- Reused existing chunk: cost `R`.
- New span of length `L`: cost `H + L + R`.

The fixed catalog event fields, file header and document name are common to all representations of a particular version and excluded from the comparison. Count them in actual footprint metrics. The DP assumes each selected new span requires a physical record. The later SHA table can reduce that cost if a span duplicates another new span, a short non-AC pattern or a zero-reference physical chunk. Consequently, DP is optimal **for this additive estimated cost model and the available matches**, not a proof of globally minimum real storage with all possible reuse interactions or arbitrary substring references.

Consider a 200-byte file containing a reusable 40-byte middle chunk. Storing all together costs `200+48+4=252`. Reusing it splits the remaining bytes into two new chunks, costing `160+2*48+3*4=268`. More reuse, but 16 bytes more total storage. If the 40-byte chunk is at an end, it saves `40-4=36` bytes under the same one-new-record assumption.

## 5.4 DP recurrence (shortest path in an implicit DAG)

Every byte boundary is a vertex. Each available chunk choice is an edge from `i` to `j>i`, weighted by its estimated cost. A path from 0 to n covers the input exactly; there are no cycles. We need the least-cost path, not Dijkstra's algorithm.

Define `dp[i]` = minimum estimated cost of the suffix beginning at `i`:

```text
dp[n] = 0

dp[i] = min(
    R + dp[i + L]                 for each AC match starting at i,
    H + R + (j - i) + dp[j]       for every i < j <= min(i+MAX, n)
)
```

All new spans from 1..MAX bytes are allowed. Thus every suffix has a feasible representation. A brute-force bounded DP takes O(n*MAX+z). This is an excellent correctness oracle for small test files, but not the final speed-optimized algorithm: at 4 MiB and MAX=512 it may examine over two billion new-span candidates.

## 5.5 Efficient final DP using a monotonic deque

This is a useful additional DSA optimization, not another chunking technique. Observe:

```text
new_cost(i,j) = H + R - i + (dp[j] + j)
```

At a fixed `i`, `H + R - i` does not depend on `j`. We only need the smallest value of `dp[j] + j` within the next MAX byte positions. Maintain a **monotonic double-ended queue** of candidate boundary indexes. This changes the expensive nested loop into an amortized O(n) scan.

Walk `i` from `n-1` to 0:

1. Remove front indexes greater than `min(i+MAX,n)`; they are outside the window.
2. Add `j=i+1` to the back. Before inserting, remove back entries whose `dp[entry]+entry` is strictly larger than the new value. They cannot be useful again. Keep equal values (older entry has the larger boundary, so it gives a longer span).
3. The front is the cheapest next boundary for a new span. Initialize the best decision to that span.
4. Iterate all matches starting at `i`; compare their reference-only costs. Pick the cheapest.
5. Store both `dp[i]` and the chosen length/ID in `choice[i]`.

Each index enters and leaves the deque at most once. Use a dedicated small array-based deque of capacity MAX+1, implemented in `dsa/queue.c`. Do not use a thread-safe queue here; the optimizer is sequential.

Conceptual C (deque functions and error handling omitted for clarity):

```c
typedef struct {
    uint32_t length;
    ChunkId id;             /* 0 = new span */
} Choice;

dp[n] = 0;
for (size_t i = n; i-- > 0;) {
    size_t j = i + 1;
    size_t last = i + max_chunk;
    if (last > n) last = n;

    while (!deque_empty(&dq) && deque_front(&dq) > last)
        deque_pop_front(&dq);
    while (!deque_empty(&dq)) {
        size_t k = deque_back(&dq);
        if (dp[k] + k <= dp[j] + j) break;
        deque_pop_back(&dq);
    }
    deque_push_back(&dq, j);

    j = deque_front(&dq);
    dp[i] = HEADER_BYTES + REF_BYTES + (j - i) + dp[j];
    choice[i] = (Choice){ .length = (uint32_t)(j-i), .id = 0 };

    for (int32_t m = head[i]; m != -1; m = next[m]) {
        Match x = matches[m];
        uint64_t cost = REF_BYTES + dp[i + x.length];
        if (cost < dp[i] ||
            (cost == dp[i] && prefer_match(x, choice[i]))) {
            dp[i] = cost;
            choice[i] = (Choice){ x.length, x.id };
        }
    }
}
```

Tie policy: lower estimated cost; if equal prefer a reused span over a new span; then longer span; then smaller chunk ID. For equal new costs, the deque keeps the larger endpoint first. This makes results reproducible regardless of the order in which workers report matches. Use checked `uint64_t` arithmetic and validate match bounds/length/ID before indexing. The loop `i-- > 0` handles empty input correctly (with the usual unsigned wrap on the final failed condition; do not use `i` after the loop).

## 5.6 Recovering the final manifest plan

```c
for (size_t i = 0; i < n; ) {
    Choice c = choice[i];
    Span s = { (uint32_t)i, c.length, c.id };
    /* append s to the output vector, check allocation */
    i += c.length;
}
```

If `id != 0`, reuse that ID. Otherwise hash the exact byte range in Section 7. Never resplit an optimizer-selected span. The plan is in ascending input order by construction. A later hash match replaces its zero ID with a canonical ID without changing start/length.

Complexity: O(n+z) time after grouping matches, O(n+z) memory including match lists, plus O(MAX) deque. Use `uint64_t dp[n+1]` and an 8-byte `Choice` array allocated on the heap, never a variable-length stack array for large files. DP remains sequential because it depends on future suffix answers. Parallelization is focused on AC and hash tasks instead.

## 5.7 Required optimizer tests

- Compare against a brute-force DP enumerating every new span for hundreds of deterministic small random cases. Compare both minimum cost and valid coverage; ties should follow the same rule.
- Include `ABCD`/`ABC`/`DEFG` greedy counterexample for the max-reuse demonstration.
- Test 40-byte middle match versus a 200-byte new span using H=48/R=4; optimum must not pay unnecessary fragmentation.
- Test adjacent exact matches, overlapping matches, repeated patterns, no matches, empty input, last-byte matches, lengths 1/MAX, and equal-cost tie cases.
- Assert reconstructed selected spans equal the incoming bytes exactly; assert estimated cost equals the sum of modeled edge costs.

---
# 6. Persistent storage, binary records and recovery

## 6.1 Text files versus binary files

Every file on disk consists of bytes. The distinction is how the application interprets them.

A text file represents information using characters and delimiters. For example, storing chunk ID 42, offset 8192 and length 256 in a CSV file might produce:

```text
42,8192,256
```

These are the ASCII characters for the decimal numbers, commas and newline. The reader must parse them. Text is easy for humans to inspect but record sizes can vary, and arbitrary content must be escaped or length-delimited.

A binary record represents those fields in a defined byte layout. The number 42 stored as a little-endian 32-bit unsigned integer is the four bytes `2A 00 00 00`. A SHA-256 digest takes 32 raw bytes instead of 64 hexadecimal characters. Text payloads in binary records are still the original text bytes; nothing is encrypted or automatically compressed by choosing a binary format.

| Property | Text/CSV/JSON files | Our binary repository records |
|---|---|---|
| Human inspection | Easy with a text editor | Use `hexdump -C` or a project inspector |
| Numeric fields | Parse decimal strings | Decode fixed-width integers |
| SHA-256 | Commonly 64 hex characters | 32 raw bytes |
| Arbitrary newlines/NUL bytes | Require escaping or explicit lengths | Explicit payload lengths preserve them |
| Random access | Possible with an offset index, but variable text parsing | Direct byte offsets and known record headers |
| Portability | Usually straightforward encoding conventions | Requires explicit byte order and format version |
| Space/speed | Depends on actual format | Often smaller for large numeric indexes; not guaranteed universally faster or smaller |

In C, `fopen(path,"rb")` opens a binary stream; `"wb"` writes/truncates it. Text and binary modes are equivalent on Linux for ordinary files, but text mode on Windows can translate newlines. Our POSIX backend uses `open`, `pread`, `write`, `fsync` and explicit binary serialization. Always operate on `(pointer,length)` byte buffers, not `strlen` for file contents. A C string terminator is not part of a file unless it was actually uploaded.

## 6.2 Final physical layout

```text
repository/                   # generated at runtime, not source code
    repo.lock                 # exclusive advisory process lock
    chunks.dat                # authoritative framed immutable chunk records
    catalog.dat               # authoritative committed version/delete event log
    chunks.compact.tmp        # temporary file only during reclamation
```

Earlier discussions proposed `chunks.dat`, `chunks.idx`, `versions.dat`, and `documents.dat`. The final plan deliberately reduces this to **two authoritative data files**: embed the chunk metadata header in `chunks.dat` and encode document/version events in `catalog.dat`. The hash table, chunk-ID offset array and version arrays are rebuilt in RAM. There is no separately persisted `chunks.idx` to become inconsistent with the payload file. There is no need to synchronize separate document and version files for a single commit.

This change preserves the same content/metadata separation and pointer-like offset lookup while simplifying recovery. Do not create the four earlier files in addition to the final format.

## 6.3 Why one packed chunk file instead of one file per chunk?

Thousands of small physical files mean many directory entries, file opens and filesystem metadata operations. A packed append-only file stores payloads and record headers sequentially. The in-memory ID index gives direct access by offset. It also permits physical reclamation through one replacement file. The trade-off is that deleting an internal record cannot normally shrink the file; compaction is needed.

All multibyte integers in the following formats are unsigned **little-endian**. Store raw 32-byte SHA-256 digests, not their hex text. The header sizes below are fixed serialized sizes, not C `sizeof` values. Use checked integer decoding and validate before allocating or adding lengths. Reject unsupported format versions. Record magic strings are exactly the listed ASCII bytes, without a terminating NUL.

## 6.4 `chunks.dat` exact schema, format v1

File header (16 bytes):

| Offset | Size | Field |
|---:|---:|---|
| 0 | 8 | ASCII `TVCHNK01` |
| 8 | 4 | `format_version = 1` |
| 12 | 4 | `next_chunk_id_floor` (initially 1; persisted high-water floor on compaction) |

Each record consists of a 48-byte header followed by `length` original payload bytes:

| Relative offset | Size | Field |
|---:|---:|---|
| 0 | 4 | ASCII `CHK1` |
| 4 | 4 | `record_bytes = 48 + length` |
| 8 | 4 | `chunk_id`, nonzero |
| 12 | 4 | `length`, between 1 and 512 |
| 16 | 32 | SHA-256 of the original payload bytes |
| 48 | length | Original bytes, no padding or extra terminator |

Example: first chunk is `HI`, second chunk is `im vaibhav` (10 bytes). These are physically stored as:

```text
File header   at 0, 16 bytes
Record C1     at 16, header 48 bytes, payload at 64, length 2
Record C2     at 66, header 48 bytes, payload at 114, length 10
Next record   at 124
```

The ID-indexed metadata stores **payload offsets**, not record-start offsets. Thus `ChunkMeta[2].offset = 114`. A chunk's physical position may change after compaction. A manifest always stores IDs, not offsets, so it does not need to be rewritten.

`next_chunk_id = max(next_chunk_id_floor, 1 + largest_complete_chunk_id)` on startup. Compaction writes the current next ID as the new file header floor so dropping the highest old ID cannot cause reuse. Reject IDs outside the configured maximum and duplicate IDs. Normal append order is increasing ID; the reader can enforce this as a sanity check. A complete but unreferenced chunk left by an interrupted import is physically present and is indexed for exact lookup, but not AC until it is referenced.

## 6.5 `catalog.dat` exact schema, format v1

File header (16 bytes):

| Offset | Size | Field |
|---:|---:|---|
| 0 | 8 | ASCII `TVCAT001` |
| 8 | 4 | `format_version = 1` |
| 12 | 4 | Reserved, must be zero |

Each event has a 28-byte fixed header, an event-dependent payload, and a 32-byte SHA-256 checksum over the header and payload (not over the checksum itself).

| Relative offset | Size | Field |
|---:|---:|---|
| 0 | 4 | ASCII `CAT1` |
| 4 | 4 | `record_bytes = 28 + payload_bytes + 32` |
| 8 | 4 | Event type: 1 = CREATE, 2 = ADD_VERSION, 3 = DELETE |
| 12 | 4 | Document ID |
| 16 | 4 | Version number (0 for DELETE) |
| 20 | 8 | Unix timestamp in seconds (UTC) |
| 28 | variable | Event payload |
| end-32 | 32 | SHA-256 checksum of preceding event bytes |

Version payload (44 + 4*k bytes):

| Size | Field |
|---:|---|
| 8 | Original byte length |
| 32 | SHA-256 of the entire original document |
| 4 | Reference count `k` |
| 4*k | Ordered chunk IDs (each u32) |

- CREATE: version number must be 1. Payload = `u32 name_length`, that many UTF-8 name bytes (no NUL terminator), then version payload. Size is `108 + name_length + 4*k` including header/checksum. Creation and version 1 are one event; there is no visible empty document before its first version.
- ADD_VERSION: payload is just version payload. Size `104 + 4*k`. Version number must equal previous latest + 1. Document must be active.
- DELETE: version number 0, empty payload. Size 60. Document must be active. Replay makes the entire document inactive. The tombstone remains in the journal.

Validate that every record length exactly matches its fields, names and input lengths are bounded, version numbers progress correctly, and every reference ID is in range. Empty documents require `k=0`, length 0 and the digest of empty input. For nonempty versions each referenced chunk has positive length, so `k <= original_length`. Before admitting a new CREATE/ADD event, reserve 60 bytes of journal capacity per active document (including a newly created one) so deletions can still be recorded even near the catalog size cap. A DELETE consumes one reserved slot. Do not persist the in-memory `refs` counters separately; recompute them from active manifests after replay.

## 6.6 Serialization helpers

`os/binary_io.c` implements fixed-width encoding/decoding, file helpers and checked bounds. Never call `fwrite(&struct, sizeof(struct), 1, file)` for a persistent record: compiler padding, pointer size, layout and byte order can differ between builds.

```c
void put_u32_le(uint8_t out[4], uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i)
        out[i] = (uint8_t)(v >> (8 * i));
}

uint32_t get_u32_le(const uint8_t in[4])
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i)
        v |= (uint32_t)in[i] << (8 * i);
    return v;
}
```

Analogous u64 helpers. Implement `write_all` and `pread_all` loops that handle short transfers, `EINTR`, EOF and other failures. Convert `uint64_t offset` to `off_t` only after checking range. Never assume a single read or write transfers the requested number of bytes. Use `_FILE_OFFSET_BITS=64` on supported Linux builds.

## 6.7 Restore and direct lookup

With the chunk metadata array loaded, retrieving chunk 42 is O(1) metadata lookup plus reading its length. To restore a version, iterate its ordered IDs, call `pread_all` for each payload, and copy to the output in order. `pread` does not alter the file descriptor's shared current position, so concurrent readers do not interfere with one another. Use a shared read lock for the complete restore so offsets and descriptor remain valid through compaction.

The engine restores into an owned buffer of at most `TV_MAX_INPUT` bytes (simple for HTTP and CLI). Stream the SHA-256 of the restored bytes and compare with the version digest; also verify total length. Return a clear integrity error rather than silently providing corrupt output. The frontend downloads original bytes, not an HTML rendering.

## 6.8 Commit protocol

A mutation is prepared in RAM first. New chunks are staged with planned IDs and input spans; the manifest is finalized, limits validated, and a replacement AC index built if eligible membership changes. Prepare the encoded event, new hash entries and private allocations before writing durable data. Any reserve/reallocation of a live metadata array must occur under the repository write lock, immediately before durable writes, not during the concurrent read phase. Reserve sufficient capacity so final publication does not normally allocate. No worker uses an index being modified.

With the repository write lock held:

1. Append complete new chunk records. Synchronize `chunks.dat` using `fsync` before referencing them. Existing chunks are immutable. If no records were appended, no new chunk-file sync is required.
2. Append one complete checksummed CREATE or ADD_VERSION event to `catalog.dat`; `fsync` it.
3. Publish the prepared chunk metadata, hash entries, version array, reference counts and new AC pointer together. Release the lock and report success.

Create both header files in an empty repository, synchronize them and their containing directory before accepting imports. If a crash leaves a partially initialized repository, only finish initialization when the existing file(s) are validated empty headers; otherwise refuse to overwrite anything. Keep `repo.lock` via `flock(LOCK_EX | LOCK_NB)` for the entire process lifetime so two server/CLI processes cannot write the same repository. `flock` is advisory and assumes all access is through TextVault. Use Linux filesystem storage inside WSL (not a network share or `/mnt/c` for durability experiments).

If any write or sync fails after persistent writes have begun, mark the repository recovery-required; reject normal reads and mutations until restart/recovery, while still allowing status/error reporting. Do not retry blindly or report that nothing changed after an ambiguous I/O failure. If a fully checksummed event is durable but the process crashes before acknowledging it, the operation may be present after reopening. The UI must refresh; the latest-content no-op check helps avoid accidental duplicate revisions. Preallocation reduces the chance of failure after commit; if publication still fails, stop serving stale data and recover from disk. This is a small ordered commit protocol, not a general ACID database.

## 6.9 Startup and recovery

`os/storage.c` and `os/catalog_log.c` load the authoritative files; `engine.c` coordinates recovery:

1. Acquire the process lock, open/create valid headers and record file sizes.
2. Scan chunk records from byte 16, checking magic, ID, length and record size. Read payloads and verify SHA-256. Fill metadata offsets and construct the exact hash table for all present chunks. If two complete records contain exactly identical payloads under different IDs, report a repository invariant violation rather than inventing a repair.
3. Scan catalog events from byte 16, checking framing and SHA-256 checksums. Apply CREATE/ADD/DELETE in sequence to in-memory document metadata. Track the largest document ID, even for deleted documents. Do not require old references from subsequently deleted documents to exist during this replay (compaction may have removed their chunks).
4. After replay, validate every **active** manifest ID and sum of lengths against its recorded length; recompute every physical chunk's reference count, and verify catalog limits. The full version digest is verified on restore and by the explicit `verify` command.
5. Construct the name index, eligible-live AC index and repository metrics. Only then accept requests.
6. If a structurally valid record header at EOF declares a payload/trailer longer than the bytes remaining, or fewer than a full record-header bytes remain, treat it as an incomplete tail and truncate to the last valid record boundary, `fsync` the repaired file, and log the recovery. For a full invalid record (bad magic, checksum/digest mismatch, impossible length, duplicate ID, invalid event, or invalid live reference), fail closed with an integrity error; do not silently truncate arbitrary corruption. A severely torn full header may therefore require manual recovery; we do not claim recovery from every power-loss pattern.
7. Once the authoritative files are valid, remove an abandoned `chunks.compact.tmp` if present. Never replace authoritative data with an unverified temp file.

If an incomplete tail had actually been referenced by a surviving active catalog event, validation detects the missing ID and refuses normal operation. Recovery must not invent payload data. Complete orphan chunks from a failed import remain present with zero refs and may be reclaimed later. Run a byte-level restore/audit test after simulated interruption. POSIX `fsync` on the file and directory plus same-filesystem `rename` support the ordering; real device/filesystem durability still has assumptions and is not proven by a process-kill test.

---

# 7. SHA-256 and exact duplicate detection

## 7.1 Why SHA-256 remains necessary after Aho-Corasick

AC matches patterns already indexed at the beginning of an import. It does not detect all duplicates among newly created spans, chunks below the pattern threshold, or zero-reference chunks awaiting compaction. Two different unmatched regions may contain identical bytes. If they both go directly to disk, the uniqueness invariant fails.

For every new span selected by the chunker or optimizer:

1. Compute its SHA-256 digest (32 bytes).
2. Use `(digest, length)` to locate candidate chunk IDs in the custom hash table.
3. Read candidate bytes using `pread` and compare using `memcmp` with the exact length.
4. Reuse an existing ID only if bytes are equal.
5. Otherwise stage a new record with a new ID.

SHA-256 is the content fingerprint. It is not the entire data structure and does not itself guarantee mathematical collision-freedom. The byte comparison makes exact deduplication correct even if hashes collide. Use a second SHA-256 over the complete input to detect unchanged versions and verify restore. Do not replace SHA-256 with FNV or xxHash in the final implementation.

## 7.2 SHA-256 C helper

Use OpenSSL's EVP digest API, not a custom cryptographic implementation. Each worker owns its own digest context. This is a small helper; all index logic remains student-written.

```c
#include <openssl/evp.h>

int sha256_bytes(const uint8_t *data, size_t len, uint8_t out[32])
{
    unsigned int out_len = 0;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return -1;

    int ok = EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1;
    if (ok && len) ok = EVP_DigestUpdate(ctx, data, len) == 1;
    if (ok) ok = EVP_DigestFinal_ex(ctx, out, &out_len) == 1;
    EVP_MD_CTX_free(ctx);
    return ok && out_len == 32 ? 0 : -1;
}
```

For batches, reuse one context per worker if profiling shows creation overhead; reset with `EVP_DigestInit_ex` for each span. Never share mutable digest contexts. Verify known SHA-256 test vectors for empty string and `abc`; use `sha256sum` as an independent tool during development.

## 7.3 Student-written hash table

Implement separate chaining with linked entries. A reusable table stores `(digest[32], length, value_id)`, allowing several candidate IDs for the same key. It is used for both chunk lookup and document-name lookup (for names, hash the name bytes and verify actual name equality). No third-party dictionary library.

```c
typedef struct HashEntry {
    uint8_t digest[32];
    uint32_t length;
    uint32_t value_id;
    struct HashEntry *next;
} HashEntry;

typedef struct {
    HashEntry **buckets;
    size_t bucket_count;
    size_t count;
} HashTable;
```

Bucket index can be computed from the first eight digest bytes interpreted as a u64 modulo a power-of-two bucket count. This is only a bucket-selection step, not a replacement for SHA-256. Use the whole 32-byte digest and length when identifying candidate entries. Start with 64 buckets and grow by doubling at a load factor of 0.75; relink entries on rehash. Implement init, insert, candidate iteration, remove (needed by name index), reserve/rehash and destroy. Use `const` lookup functions during worker search. Do not keep an iterator alive across mutations.

There are two collision types:

- Bucket collision: different hashes map to the same bucket. The linked chain resolves it.
- Full digest collision: digest and length match but content differs. Keep distinct candidate IDs, verify bytes, and insert the genuinely different payload as its own record.

Expected candidate lookup is O(1) at a controlled load factor, with O(k) for k candidates/chain worst case. Hashing and byte equality cost O(L) for a span of length L. Never describe full-file deduplication as O(1).

## 7.4 Parallel candidate checks and single-owner final decisions

Workers take batches of new spans. They calculate digests and look up the immutable committed table. If they find a byte-identical candidate, return its ID; otherwise return a miss and the digest. I/O errors must propagate, not be interpreted as a miss. All workers finish before table mutations begin.

The owner processes spans in original order. For each miss, recheck against committed candidates and a temporary pending hash table containing newly staged unique chunks. Compare pending candidates directly against immutable input spans in RAM. This prevents two workers with the same new text from causing duplicate writes, even when both found a miss in the committed table.

```text
Worker A: hash("hello world") -> no committed match
Worker B: hash("hello world") -> no committed match
Owner processes A -> stage C42, add to pending table
Owner processes B -> same hash and same bytes in pending table -> reuse C42
One physical record, two manifest references
```

Reserve the new chunk IDs only in the staged transaction until append; if the import fails before writing, no new IDs become persistent. References are finalized before building a candidate AC index or encoding the catalog event. A reused zero-ref record is marked live only on successful commit, with no additional payload write.

---

# 8. Version catalog, queries, deletion and compaction

## 8.1 Version catalog and query operations

Use a dynamic array of document slots indexed by ID and a dynamic array of `Version` objects per document. Version numbers are contiguous (1, 2, ...); there are no arbitrary version deletions. Use a SHA-256 name hash table to locate an active document by exact name. No skip list. `dsa/catalog.c` is responsible for the in-memory model, not file writes.

| Query | Implementation | Complexity (excluding output/content I/O) |
|---|---|---|
| Document by ID | Direct array access | O(1) |
| Exact active name | Hash table + exact name check | Expected O(1) candidate lookup |
| Version by number | `versions[number-1]` | O(1) |
| List version history | Traverse version array | O(number of versions) |
| Chunk metadata by ID | Direct chunk table access | O(1) |
| Reconstruct version | Read ordered chunk payloads | O(number of refs + bytes read) |
| Compare two version maps | Build temporary ID set/counts, compare occurrence counts | Expected O(refs in both versions) |
| List documents referencing a chunk | Traverse active manifests and report occurrences | O(total active refs + output) |

A reverse-reference result contains `(document_id, version_number, chunk_position, byte_start)`. For the initial prototype, compute it on demand by scanning active manifests; `refs` counters answer how many references exist without a scan. This deliberately avoids maintaining a second reverse index on every mutation. Add a per-chunk occurrence list only if query benchmarks show a need; correctness and deletion are simpler without it. The dashboard can show the first page of occurrences and a total count. No keyword index is needed to demonstrate fast document/version queries.

Optional full-text search: implement streaming literal KMP over the logical sequence of each selected version (current or history), carrying matcher state across adjacent chunks. This correctly handles words split between chunks; it is a scan, not an inverted index. A dedup-aware inverted index is a separate later feature and must handle boundary-spanning tokens. Do not silently claim keyword search is part of the core if it is not implemented.

## 8.2 Deletion: the exact policy

**Deleting a document deletes its entire visible history, but does not delete chunks still referenced by other active documents or retained versions.** It does not touch the original file on the user's computer. There is no undo/trash for a deleted document in core. The UI asks for confirmation and explicitly states how many versions will be deleted.

Suppose:

```text
Document A, V1 = [C1, C2, C3]
Document A, V2 = [C1, C4, C3]
Document B, V1 = [C1, C3, C5]

Refs before delete: C1=3, C2=1, C3=3, C4=1, C5=1
```

Delete document A (two versions, six occurrences):

| Chunk | Before | Removed | After | Result |
|---|---:|---:|---:|---|
| C1 | 3 | 2 | 1 | Retained for B |
| C2 | 1 | 1 | 0 | Reclaimable |
| C3 | 3 | 2 | 1 | Retained for B |
| C4 | 1 | 1 | 0 | Reclaimable |
| C5 | 1 | 0 | 1 | Retained for B |

Document B restores exactly as before. C2 and C4 are no longer part of the live AC dictionary. Every occurrence is counted, including repeated IDs in a single version. If a new revision removes a chunk but an older version still contains it, its reference count does not decrease until that document's history is deleted.

### Deletion procedure

1. Obtain exclusive mutation ownership. Find active document by ID. Precompute the exact decrement per occurrence and validate no underflow. Prepare the DELETE event and, if needed, replacement AC index for the future live set before writing.
2. Under repository write lock, append and `fsync` the 60-byte tombstone event.
3. Apply reference decrements; remove the active name from its hash table; mark inactive and release its version arrays/name; update statistics and swap the AC index if required. No readers can see an intermediate state.
4. Return deleted version count, released occurrence count, newly zero-reference chunk count, newly reclaimable bytes (including their 48-byte record headers), and current repository stats. Deleted versions and chunks with zero live refs are no longer exposed via normal read/preview/restore APIs.
5. A repeated DELETE of an inactive or unknown document returns `not found`; IDs are not reused.

The authoritative exact content hash table keeps zero-ref physical records until compaction. If the user explicitly uploads the same content again, an exact hash match can revive a physical record; it is not a recovery of the deleted document or its name/history. AC searches only live patterns. Logical deletion is not secure erasure: payload bytes can remain until reclamation, and the catalog log retains tombstones, names and historical references. No security or privacy deletion guarantee is claimed.

## 8.3 Physical reclamation (compaction)

Why not immediately remove a dead chunk from the middle of `chunks.dat`? All later offsets would change, and moving file bytes for every delete would be slow and risky. Instead expose a separate **Reclaim space** button and CLI command.

Compaction algorithm in `os/storage.c`:

1. Obtain mutation ownership and the write lock; all workers must be idle. Verify refcounts from active manifests (or run an invariant check). If no dead records, return a no-op.
2. Create `chunks.compact.tmp` in the same repository directory using exclusive creation. Write the new file header with the current `next_chunk_id` floor.
3. Traverse present chunks in ascending ID order. Copy only chunks with `refs > 0`, preserving ID, digest and exact bytes. Validate reads and digests. Collect new payload offsets in a temporary chunk table; build a replacement exact hash table from copied records. No manifests need to change.
4. Synchronize the temporary file. Verify expected file size and live reference validity against the staged table.
5. Atomically `rename` temp to `chunks.dat` on the same filesystem, then `fsync` the repository directory. Keep the already-open temp descriptor as the new store descriptor (it refers to the renamed inode). Close the old descriptor after all readers are excluded.
6. Publish new offsets, present flags and exact hash table, keeping all live refcounts and the unchanged AC dictionary. Report physical bytes reclaimed. If anything fails before rename, discard temp and leave the original store authoritative. If rename has occurred but directory synchronization/publication fails, fail closed and reopen; do not continue using stale offsets.

Both the old and new chunk files contain every live chunk, so the unchanged catalog remains valid whichever complete file survives an interruption around rename, assuming normal filesystem atomic replacement/durability semantics. Startup checks the actual file and ignores stale temp after validation. Temporary disk space roughly equal to the surviving chunk file is required. Catalog log size is not reduced by this operation; old deleted records remain for replay and non-reused document IDs. For this bounded EL prototype, do not implement journal compaction or secure wipe.

## 8.4 Deletion/reclamation demo

Create two documents sharing a large chunk, create another revision of the first document, delete the first, and restore the second. Show that only zero-reference chunks enter the reclaimable category. Then compact and show the reduced `chunks.dat` size, unchanged surviving IDs, changed offsets if applicable and exact restored bytes. Repeat after restart to demonstrate that reference counts and deletion survive replay.

---

# 9. OS architecture: Pthreads, queues, synchronization and I/O

## 9.1 Thread model

The backend uses one repository engine shared by the CLI or HTTP server. No subprocess is spawned per upload and no thread is created per chunk. The application has a fixed reusable worker pool, a single mutation owner (the command thread or the current HTTP mutation handler), and independent read/status handlers. Use one import/delete/compact at a time; concurrent read requests can see the last committed repository until publication.

```mermaid
flowchart TD
    I[Stable input buffer] --> M[Parallel regional AC matching]
    M --> G[Group matches by starting offset]
    G --> D[Sequential cost-aware DP]
    D --> H[Parallel SHA-256 and candidate verification]
    H --> O[Single mutation owner: final dedup and staged index]
    O --> W[Append chunks and sync]
    W --> C[Append catalog event and sync]
    C --> P[Publish consistent state]
    P --> Q[Version, chunk and statistics queries]
```

Worker tasks never mutate the AC index, persistent files, version catalog or committed hash table. The owner never mutates those objects while a worker batch is active. This phase barrier is simpler than per-character locking or a sophisticated concurrent hash table.

## 9.2 Parallel AC with correct boundary handling

Divide an input of length n into owned half-open regions `[a,b)` of about 256 KiB. Each task starts at the automaton root at a, scans through `min(n, b + M - 1)`, and reports only matches whose starting offset is in `[a,b)`. `M` is the actual longest eligible pattern; if no patterns, skip matching. A maximum length of 512 means up to 511 extra bytes per task.

```text
Owned region A: [0, 262144)
Owned region B: [262144, 524288)
A scans to 262655 (exclusive, if input permits)
B starts exactly at 262144, also scans its right overlap
```

A match crossing the original A/B boundary is detected by A if it starts there. B may detect other matches starting in B; it must never emit a match whose start is before its own region. All occurrences have exactly one owner. No left overlap is required under the start-ownership rule because a pattern starting at or after a can be recognized from a root scan beginning at a. Verify this with a serial reference matcher, including patterns longer than a small test region.

```c
typedef struct {
    const Automaton *ac;
    const uint8_t *data;
    size_t input_length;
    size_t owned_begin;
    size_t owned_end;
    size_t scan_end;
    /* Result vector is owned by this task. */
} MatchTask;
```

Each task writes a private vector of matches, not a shared vector requiring a lock on each byte. Use a shared C11 atomic match counter to enforce the total match cap when reporting owned matches; exceeding it sets a failure/cancel flag. All tasks must still complete or acknowledge cancellation so the owner can wait safely and free results. Bound allocation capacity and propagate OOM. Merge private arrays after the barrier and build the `head/next` arrays for DP. Deterministic tie-breaking ensures the same output for 1 or 4 workers. This is actual parallel string scanning, not merely a simulated CPU scheduling algorithm.

Total input visits include overlap: about `n + (regions-1)*(M-1)` at worst, plus output processing. Thread count is not necessarily speedup; memory bandwidth, cache misses and synchronization matter. Use a serial direct function on tiny inputs when it is more efficient, but benchmark with a controlled override to compare identical algorithms. Record which path ran.

## 9.3 Parallel hash and verify tasks

The DP output identifies the spans that still require hashing. Group them into batches of about 128 spans. Each task uses private EVP context(s) and an immutable view of the committed exact hash table. `pread` reads candidate payloads at stored offsets without modifying a shared file position. Return one result per span: digest, matching ID (0 if miss), and status. After the barrier the owner makes final pending-table decisions in original order (Section 7).

No thread is spawned for an individual 32-byte chunk. Batching is important because scheduling overhead can exceed the useful work on tiny tasks. No worker reads from an index being rehashed. Hashing and AC do not need to run simultaneously for one import; a reusable pool handles both phases. DP is sequential; AC construction, journal publication and compaction are mostly sequential in this version.

## 9.4 Bounded task queue and producer-consumer synchronization

`dsa/queue.c` implements a plain circular ring of task pointers with `front`, `rear`, `count`, and capacity. It has no mutex or semaphore. `os/thread_pool.c` wraps the ring with POSIX synchronization:

```c
typedef struct {
    TaskRing queue;
    pthread_mutex_t queue_lock;
    sem_t empty;
    sem_t full;
    pthread_mutex_t done_lock;
    pthread_cond_t done_cv;
    size_t pending;
    pthread_t *threads;
    size_t worker_count;
} ThreadPool;
```

Initialize `empty=capacity`, `full=0`, and `pending=0`. The owner produces tasks and workers consume them:

```c
/* Producer, simplified: check all return values in real code. */
sem_wait_retry(&pool->empty);
pthread_mutex_lock(&pool->queue_lock);
ring_push(&pool->queue, task);
pthread_mutex_unlock(&pool->queue_lock);
sem_post(&pool->full);

/* Consumer */
sem_wait_retry(&pool->full);
pthread_mutex_lock(&pool->queue_lock);
Task *task = ring_pop(&pool->queue);
pthread_mutex_unlock(&pool->queue_lock);
sem_post(&pool->empty);
```

`sem_wait_retry` retries only `EINTR`; other failures propagate. Workers perform computation outside the queue mutex. Initialize batch pending count before enqueuing; every submitted task (including failed/cancelled ones) records status and decrements pending under `done_lock`; signal `done_cv` when zero. The owner waits in a `while (pending != 0)` loop with `pthread_cond_wait`. If submission fails, account for tasks never submitted and wait for those already submitted. Do not free buffers or indexes while any task remains active.

Use preallocated task/result slots per batch rather than a bounded result queue. The owner can submit all work without deadlocking because workers never block trying to push a completed result to a full second queue. This is a deliberate simplification of the earlier pipeline sketch. Task records live until `pool_run` returns. Keep the same pool alive across imports. Shutdown only when no batch is active, enqueue one STOP task per worker, join every thread, then destroy semaphores, conditions and mutexes. If partial pool initialization fails, shut down and join only successfully created threads.

## 9.5 Repository locking and ownership rules

| Lock / coordination | Protects | When held |
|---|---|---|
| `mutation_lock` (mutex) | Exclusive import/delete/compact ownership | Entire mutation; concurrent mutations receive busy/409 |
| `repo_lock` (reader-writer lock) | Published metadata, store descriptor, offset validity, AC publication | Read/query snapshots or restore; exclusive during durable write + publication/compaction |
| `queue_lock` | Ring buffer indexes and contents | Only enqueue/dequeue, never computation |
| `done_lock` + condition | Pending batch counter | Completion updates and wait |
| `status_lock` | Progress, last operation result and timing snapshots | Short copies/updates, never file I/O |
| `repo.lock` / `flock` | Repository ownership across processes | Entire process lifetime |

Lock acquisition order for a mutation: `mutation_lock`, then `repo_lock` only when needed. Do not hold `repo_lock` while waiting for worker completion. Status locks should not be nested with other locks; copy values under the appropriate lock, release it, then publish progress. Query handlers never take `mutation_lock`. They hold a read lock for metadata snapshots and for a restore's actual reads; return owned copies, not pointers into mutable arrays. Release before network response. During long compaction reads may wait; `/api/status` still works independently. All failure exits release locks and free their owned resources. Do not use `volatile` as a substitute for synchronization.

The race-condition demo: two workers find the same missing hash, but the single mutation owner checks the pending index and assigns one ID. The critical section is not an enormous lock around the entire matching loop. It is the consistent publication of the prepared storage and metadata transaction. Mutexes, semaphores, condition variables and shared immutable memory have distinct purposes.

## 9.6 File I/O and optional virtual-memory experiment

Core uses a stable input buffer owned by the engine. The CLI uses a bounded read of the input file; the HTTP adapter collects the bounded request body. Never let workers scan bytes that a client or caller can mutate concurrently. The same input buffer is shared read-only by all worker tasks.

`os/input.c` can optionally implement an `mmap(PROT_READ, MAP_PRIVATE)` benchmark path for immutable, locally prepared input files. A mapping exposes file bytes through virtual addresses; the OS loads pages as required. Mapping length must be nonzero, `MAP_FAILED` checked, and the mapping kept alive until the last worker finishes. `MAP_PRIVATE` does not make an externally truncated file safe; only map a stable owned/test input. Empty files use the normal zero-length path. Compare read-buffer versus mmap using the same workload and report end-to-end time/page faults. Do not claim TextVault implements kernel paging or that mmap always wins.

An optional application LRU cache for restore can use a hash table plus doubly linked list of immutable chunk payloads, limited by bytes; eviction removes least recently used. It may duplicate the Linux page cache, so defer until measurements show a benefit. If added, a separate cache mutex is needed, and compaction/deletion must invalidate or exclude dead chunks. Core does not implement a kernel scheduler or a virtual-memory replacement policy. The strong OS contribution is real Pthreads, multicore matching, producer-consumer coordination, synchronization, POSIX I/O, persistence and reclamation.

---
# 10. Frontend and HTTP API

## 10.1 Technology and boundary between UI and engine

Use plain HTML, CSS and vanilla JavaScript. No React, Node.js, Python, Flask or separate backend service. Use a small HTTP adapter written in C with GNU libmicrohttpd; cJSON is used only for serializing/parsing JSON; initialize any hooks before server threads start, avoid global error-pointer APIs, and keep JSON objects request-local. OpenSSL provides SHA-256. The data structures, algorithms, persistence and worker pool are implemented by the students in C, not delegated to libraries.

The C executable serves static assets and REST-style endpoints from the same origin at `http://127.0.0.1:8080`. Use `MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_THREAD_PER_CONNECTION` with a small connection limit (e.g. 16), bounded request bodies and request timeouts. This allows a long mutation request to run without blocking a separate progress request. HTTP connection threads are distinct from the measured matching worker pool. Do not use the HTTP library's threads as evidence that the custom worker pool works.

Use libmicrohttpd's per-request context: allocate on the first callback, append raw upload bytes on callbacks with nonzero `upload_data_size`, set consumed size to zero, and execute the engine call exactly once after upload completion. Free request context on completion/abort via its completion callback. Treat browser file contents as bytes, not as a NUL-terminated string. Use raw `application/octet-stream` upload bodies rather than building a multipart parser. The user-visible filename is passed as a URL-encoded query parameter for CREATE. Check the decoded name length and UTF-8 validity, reject controls/path separators, and never use it as an internal storage path. Apply the maximum input bound during accumulation, not only after reading the complete upload. For a local prototype, no browser uploads larger than 4 MiB.

Bind only to loopback (explicit socket address), do not enable CORS, and reject unexpected Host/Origin values for mutations; require a same-origin custom `X-TextVault-Request: 1` header for mutating browser calls. A cross-origin webpage must not be able to perform silent local mutations. This is basic local-interface hygiene, not an authenticated or production-ready service. Never render uploaded text as HTML; use DOM `textContent`. Serve only an explicit allowlist of static files, not arbitrary paths. Validate all parsed numeric IDs and limits. Return JSON errors, not raw stack traces or system paths.

## 10.2 Dashboard layout

Design a clean engineering dashboard with a left sidebar (Documents, Architecture, Chunk Store, Performance), main content, and status strip. Use restrained colors with a consistent legend, readable monospaced labels for IDs and digests, and accessible contrast. It should work at normal laptop screen width without an enormous scrolling graph.

### Screen A: Repository overview and document library

Show at the top:

- Number of active documents and retained versions.
- Logical bytes across all retained versions; live unique payload bytes; physical repository bytes.
- Actual net space saved (can be negative for very small/unique text); reclaimable bytes; last operation time.

Below, show a searchable document table with name, ID, latest version, version count, logical history size and actions. A file picker plus name field creates a new document. Selecting an existing document opens its version page; a separate Add version button uploads revised content to that document ID. If the latest revision is unchanged, show `Unchanged: no version created`, not a fabricated saving event.

Actions: create, add revision, view version history, download/restore a chosen version, compare versions, delete document with confirmation, reclaim space with confirmation. Search by document name/ID; exact-name lookup is supported by the C hash table. For substring filtering of a small displayed list, browser-side filtering is acceptable as presentation only.

### Screen B: Version history and chunk mapping

The diagram is the main EL demonstration. Render using SVG in the browser, not a generated screenshot. Data comes from the C backend's version maps. For a small demo show the ordered references on the left and one box for each distinct physical chunk on the right. Draw arrows from every occurrence to its chunk ID.

```text
OS_Notes V1: [C1] ----> C1 (shared, 200 B)
             [C2] ----> C2 (old text, 180 B)
             [C3] ----> C3 (shared, 210 B)
OS_Notes V2: [C1] ----> same C1
             [C4] ----> C4 (new text, 190 B)
             [C3] ----> same C3
```

Actual graph should use correct distinct node coordinates and one edge per displayed occurrence. Include byte lengths, logical positions, current reference counts and actual storage offsets (debug/EL toggle). Distinguish by text/legend as well as color:

- Shared/reused chunk: green.
- Newly allocated chunk during last import: amber.
- Retained historical-only content: muted gray.
- Dead physical records: gray/red in the Chunk Store screen only, not in live version diagrams.

For historic views, do not label a chunk as newly stored at that time unless the backend has retained that fact. Core persists IDs and versions, not per-occurrence creation flags. A history comparison can accurately label IDs shared with the selected prior version versus IDs absent from that prior version (which may already have existed elsewhere). Last-import results can distinguish AC reuse, hash reuse and fresh allocation. Display this distinction in the legend. A repeated occurrence of a new ID is still a reference to one physical record. Limit graph display to a page of 50-100 references per selected version, show the full count, and offer a paginated table. Avoid thousands of SVG edges.

Click a chunk node to inspect ID, digest as 64 hex characters, length, offset, reference count, first page of referencing versions and preview of its actual bytes. Decode preview bytes with `TextDecoder` for display only. If a chunk cuts a UTF-8 code point, the preview may show replacement characters; the complete restored file must remain byte-exact. Use `textContent`, not `innerHTML` for untrusted text. Offer a complete version preview with size cap and a download action.

### Screen C: Architecture and live processing

Render a fixed labeled flow showing actual stage data:

```text
Input -> Read -> AC matching [worker 1 ... N]
      -> Merge -> DP selection -> SHA-256 [worker 1 ... N]
      -> Final dedup -> Prepare AC if changed -> Store / fsync
      -> Version commit -> Publish new index and metadata
```

Highlight active/completed/skipped stages. Show region ownership and overlap, processed bytes, candidate count, selected reused spans, new spans, hash hits, final new unique chunks, queue occupancy and number of workers. Stage timing must follow real measurements. The staged index rebuild occurs before durable commit (Section 6); final index publication occurs after commit. For a no-op import, skipped stages are shown as skipped. A progress estimate may use counters (e.g. finished tasks / total tasks); do not invent smooth percentages for a sequential stage that has no such progress counter. Poll `/api/status` approximately 300-500 ms while an operation is running. Very fast stages may finish between polls; show final measured stage history rather than artificial delays.

### Screen D: Chunk store and deletion/reclamation

Table with chunk ID, length, SHA prefix, offset, current refcount and status (`live` / `reclaimable`). Dead chunk previews and reverse refs are not exposed. Show the number of zero-ref physical records and their total payload + record-header bytes. Before deletion, show selected document name and number of revisions. After deletion, show how many logical references were removed and how many chunks remain shared. The Reclaim space button runs compaction; display before/after physical file sizes, bytes reclaimed, and confirmation that live versions were preserved. Do not claim disk usage shrank on logical deletion alone.

### Screen E: Performance and experiments

Display last operation stage timings, candidate count, index state/edge count, index rebuild time, physical/logical bytes, and worker configuration. Load benchmark CSV or JSON generated by the C benchmark executable for multi-run charts. A simple SVG bar/line chart is enough; no plotting dependency is required. Include:

- Storage size: full-copy baseline, fixed-size dedup, whitespace dedup, AC+greedy, AC+DP.
- Ingest throughput and speedup for 1, 2, 4, 8 workers.
- Index rebuild cost and RAM as unique content/versions grow.
- Optional read versus mmap results.

Label unrun benchmarks `Not measured`. Never prepopulate fake speedups, saved bytes or accuracy numbers. Configuration inputs (thread count, test settings) may require restarting the server for the core implementation. Display the actual configuration and provide commands to run the experiments; no complex runtime worker-pool reconfiguration is required.

## 10.3 API contract

All JSON responses use an object with `ok: true` and `data`, or `ok: false` and `error: {code, message}`. IDs are validated positive integers. Default list pagination `offset=0, limit=100` (maximum 200); return total and next offset. Version maps and reverse references may be paginated. Raw byte responses are exceptions to the JSON envelope.

| Method + path | Input | Result |
|---|---|---|
| `GET /` | none | `index.html` |
| `GET /style.css`, `GET /app.js` | none | allowlisted static assets |
| `GET /api/stats` | none | actual committed repository metrics, caps, config |
| `GET /api/status` | none | operation stage, progress, busy flag, timings, last result |
| `GET /api/documents` | offset/limit, optional exact `name` | active docs only |
| `POST /api/documents?name=...` | raw file bytes | create doc + V1, import stats |
| `GET /api/documents/{id}` | none | active doc details |
| `GET /api/documents/{id}/versions` | offset/limit | list version metadata |
| `POST /api/documents/{id}/versions` | raw file bytes | add revision or unchanged |
| `GET /api/documents/{id}/versions/{v}` | offset/limit | version metadata and ordered chunk map |
| `GET /api/documents/{id}/versions/{v}/download` | none | verified exact bytes, octet-stream |
| `GET /api/documents/{id}/compare?from=1&to=2` | version numbers | shared/new-to-selection/removed IDs and counts |
| `DELETE /api/documents/{id}` | confirmed UI action | tombstone + deletion metrics |
| `GET /api/chunks` | offset/limit, `status=all/live/dead` | physical metadata, no payload |
| `GET /api/chunks/{id}` | none | live metadata only |
| `GET /api/chunks/{id}/bytes` | none | raw live chunk payload |
| `GET /api/chunks/{id}/refs` | offset/limit | active logical occurrences |
| `POST /api/reclaim` | no body | compaction result |

An optional `GET /api/benchmarks` endpoint returns real benchmark summaries from a configured results file; otherwise have the user load generated CSV in the UI. No arbitrary file download routes.

Typical response for a version map (illustrative, not measured):

```json
{
  "ok": true,
  "data": {
    "document_id": 7,
    "version": 2,
    "byte_length": 410,
    "chunk_count": 2,
    "offset": 0,
    "total": 2,
    "chunks": [
      {"id": 42, "position": 0, "start": 0, "length": 200,
       "storage_offset": 64, "refs": 3},
      {"id": 65, "position": 1, "start": 200, "length": 210,
       "storage_offset": 1142, "refs": 1}
    ]
  }
}
```

Import response includes `document_id`, `version`, `unchanged`, `input_bytes`, `ac_reused_bytes`, `hash_reused_bytes`, `new_unique_payload_bytes`, `new_unique_chunks`, `manifest_refs`, `physical_bytes_added`, `stage_ms`, and `workers`. Define the reuse metrics without double counting: each logical span is classified exactly once as AC reused, exact-hash reused (including repetition of pending chunks), or first occurrence of a newly allocated ID. Their byte lengths sum to input length. Last import result can also include a paginated/bounded span list with this classification for the graph; it is transient and need not be persisted. No-op imports report `unchanged` and zero physical growth, separately from actual dedup imports.

HTTP statuses: 200 success/unchanged, 201 new doc/version, 400 invalid fields, 404 not found/deleted, 409 busy/active-name conflict, 413 input too large, 422 repository/algorithm cap reached, 500 I/O or integrity failure, 503 repository requires recovery. Disallow normal reads and writes while engine is in a recovery-required state; retain status/error reporting. Disable mutation buttons while busy and refresh state on ambiguous failures. A request timeout/disconnect is not proof of rollback.

Browser upload example (implementation belongs in `frontend/app.js`):

```js
async function createDocument(file, name) {
  const res = await fetch(`/api/documents?name=${encodeURIComponent(name)}`, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/octet-stream',
      'X-TextVault-Request': '1'
    },
    body: file
  });
  const result = await res.json();
  if (!res.ok || !result.ok) throw new Error(result.error?.message ?? 'Import failed');
  return result.data;
}
```

The frontend is a presentation layer. It does not perform deduplication, hashing, match selection, storage accounting or version reconstruction. All authoritative results come from C. Use `textContent`, DOM-created SVG nodes and event handlers. The final UI must call real APIs, not simulate algorithms from hardcoded JSON.

---

# 11. Exact repository structure and module contracts

## 11.1 Target source tree

Keep OS and DSA folders physically separate. The root is a thin integration layer. Every core source file is C. The four principal folders are `dsa/`, `os/`, `frontend/`, and `docs/`; `tests/` and `bench/` are independent C verification tools. Do not create a separate Python/Node backend.

```text
TextVault/
|-- README.md
|-- Makefile
|-- .gitignore
|-- main.c
|-- engine.c
|-- engine.h
|-- config.h
|-- types.h
|
|-- dsa/
|   |-- vector.c
|   |-- vector.h
|   |-- queue.c
|   |-- queue.h
|   |-- chunker.c
|   |-- chunker.h
|   |-- aho_corasick.c
|   |-- aho_corasick.h
|   |-- optimizer.c
|   |-- optimizer.h
|   |-- sha256.c
|   |-- sha256.h
|   |-- hash_table.c
|   |-- hash_table.h
|   |-- chunk_table.c
|   |-- chunk_table.h
|   |-- catalog.c
|   `-- catalog.h
|
|-- os/
|   |-- binary_io.c
|   |-- binary_io.h
|   |-- input.c
|   |-- input.h
|   |-- storage.c
|   |-- storage.h
|   |-- catalog_log.c
|   |-- catalog_log.h
|   |-- thread_pool.c
|   |-- thread_pool.h
|   |-- parallel.c
|   |-- parallel.h
|   |-- metrics.c
|   `-- metrics.h
|
|-- frontend/
|   |-- server.c
|   |-- server.h
|   |-- index.html
|   |-- style.css
|   `-- app.js
|
|-- docs/
|   |-- IMPLEMENTATION_PLAN.md
|   |-- ARCHITECTURE.md
|   |-- FILE_FORMAT.md
|   |-- API.md
|   |-- TEST_REPORT.md
|   `-- EL_REPORT.md
|
|-- tests/
|   |-- test_main.c
|   |-- test_dsa.c
|   |-- test_storage.c
|   |-- test_engine.c
|   |-- test_parallel.c
|   `-- test_recovery.c
|
|-- bench/
|   |-- benchmark.c
|   |-- dataset.c
|   `-- dataset.h
|
|-- build/                  # generated objects / binaries, gitignored
|-- repository/             # generated data, gitignored
|   |-- repo.lock
|   |-- chunks.dat
|   `-- catalog.dat
`-- results/                # generated benchmark CSV/JSON, gitignored
```

Place this document in `docs/IMPLEMENTATION_PLAN.md`. The other documents are concise derived references, not five copies of the same plan. Generate `ARCHITECTURE.md`, `FILE_FORMAT.md` and `API.md` from the implemented contract as it stabilizes. `TEST_REPORT.md` and `EL_REPORT.md` contain actual measured results and observations after testing. If the optional LRU cache or keyword search is approved later, add `dsa/lru_cache.c/.h` or `dsa/text_search.c/.h`; they are not empty placeholders in the core tree. Do not create a `skiplist.c` file.

## 11.2 File responsibilities: root

| File | Responsibilities |
|---|---|
| `config.h` | Default bounds, record sizes, worker count, feature switches; no mutable globals |
| `types.h` | Shared IDs, spans, matches, digest, status codes and result types |
| `main.c` | Parse arguments, open engine, dispatch CLI or local server, shut down cleanly |
| `engine.c/.h` | Coordinate stages, validate requests, mutation ownership, publish commits, expose high-level queries, integrate DSA and OS |
| `Makefile` | Compile C modules, link dependencies, test/sanitize/benchmark targets |
| `README.md` | Build/run steps, simple demo, directory guide and limitations |

The engine may depend on both `dsa` and `os`. DSA algorithms do not depend on the engine, file descriptors, HTTP or Pthreads. OS modules call DSA functions as needed. Frontend server calls engine APIs, not internal hash tables or storage functions directly. Keep module headers small. Prefer opaque engine handle to exposing all locks to frontend code.

## 11.3 File responsibilities: DSA

| Module | Responsibilities and representative functions |
|---|---|
| `vector.c/.h` | Checked growable arrays, `reserve_array(void **p, size_t *capacity, size_t need, size_t element_size)`, overflow checks |
| `queue.c/.h` | Plain pointer ring for worker queue; index deque for BFS and DP; init/push/pop/front/back/destroy. No locks |
| `chunker.c/.h` | `chunk_initial(data,n,config,out)`, fixed-size comparison baseline; output `Span` vector |
| `aho_corasick.c/.h` | `ac_init`, `ac_insert`, `ac_build`, `ac_scan_region`, `ac_destroy`, sparse state/edge storage and failure/output links |
| `optimizer.c/.h` | Group matches by start; greedy, max-reuse teaching DP, cost DP with deque, brute-force cost oracle for tests; recover ordered spans |
| `sha256.c/.h` | OpenSSL EVP digest wrapper, streaming digest helpers if needed, digest hex display |
| `hash_table.c/.h` | SHA digest/length candidate map, insert/remove/lookup/resize, separate chaining |
| `chunk_table.c/.h` | Growable stable-ID metadata array, offset/length/digest access, increment/decrement refs, physical/live counts |
| `catalog.c/.h` | Document array, per-doc version arrays, name hash lookup, apply logical create/add/delete, list and compare, reverse-ref scan |

DSA tests use small byte arrays and toy patterns without creating a repository. `aho_corasick` accepts a callback or match-vector collector; it does not open chunk files. `catalog` does not write the event log itself. The engine coordinates refcounts between catalog and chunk table, rather than burying duplicate logic in both layers.

## 11.4 File responsibilities: OS

| Module | Responsibilities and representative functions |
|---|---|
| `binary_io.c/.h` | LE serialization, checked exact read/write, append helpers, fsync and directory sync, file size |
| `input.c/.h` | Bounded input file snapshot; optional immutable mmap benchmark adapter; ownership/free |
| `storage.c/.h` | Repository process lock, chunk-file header/record validation, append/read, restore payload access, physical compaction preparation and replacement |
| `catalog_log.c/.h` | Encode/decode CREATE/ADD/DELETE, checksum validation, journal replay, append/sync |
| `thread_pool.c/.h` | Pthread lifecycle, circular task ring, mutexes, semaphores, batch condition/barrier, shutdown |
| `parallel.c/.h` | Match-region task construction, overlap and private results, cap/cancel coordination, batch hashing/verification, serial reference path |
| `metrics.c/.h` | Monotonic timings, per-stage counters, queue stats, `stat` logical file sizes, optional `getrusage` RSS/page faults, CSV generation helpers |

Representative APIs (the implementation can use consistently named status enums and typed vector wrappers instead of these signatures, but keep the module responsibilities and ownership unchanged):

```c
/* dsa */
TvStatus chunk_initial(const uint8_t *data, size_t len,
                       const TvConfig *cfg, SpanVec *out);
TvStatus ac_insert(Automaton *ac, const uint8_t *data,
                   uint32_t len, ChunkId id);
TvStatus ac_build(Automaton *ac);
TvStatus ac_scan_region(const Automaton *ac, const uint8_t *data,
                        size_t len, size_t begin, size_t end,
                        MatchSink sink, void *ctx);
TvStatus optimize_cost(size_t len, const MatchVec *matches,
                       const TvConfig *cfg, SpanVec *out);

/* os */
TvStatus store_read(const ChunkStore *store, const ChunkMeta *meta,
                    uint8_t *out, size_t out_capacity);
TvStatus store_append(ChunkStore *store, ChunkId id,
                      const uint8_t *bytes, uint32_t len,
                      const uint8_t digest[32], uint64_t *payload_offset);
TvStatus pool_run(ThreadPool *pool, Task *tasks, size_t count);
TvStatus parallel_match(ThreadPool *pool, const Automaton *ac,
                        const uint8_t *data, size_t len, MatchVec *out);
```

`ac_scan_region` accepts the owned interval and computes the right overlap from the AC's maximum pattern length. The same search function is used in the serial and parallel modes. The match sink returns a status so allocation/cap failure can stop scanning safely. Keep internal helpers `static` where possible.

## 11.5 Engine contract

`engine.h` exposes a small stable interface, e.g.:

```c
typedef struct Engine Engine;
TvStatus engine_open(Engine **out, const char *repo_path, const TvConfig *cfg);
void engine_close(Engine *e);
TvStatus engine_create(Engine *e, const char *name,
                       const uint8_t *data, size_t len, ImportResult *out);
TvStatus engine_add_version(Engine *e, DocumentId id,
                            const uint8_t *data, size_t len, ImportResult *out);
TvStatus engine_restore(Engine *e, DocumentId id, uint32_t version, ByteBuf *out);
TvStatus engine_delete(Engine *e, DocumentId id, DeleteResult *out);
TvStatus engine_reclaim(Engine *e, ReclaimResult *out);
TvStatus engine_verify(Engine *e, VerifyResult *out);
```

Add list/get/compare/status/stats query functions as required by Section 10. Every returned allocated result has a paired destroy/free function; callers own returned buffers. Inputs are borrowed for the duration of a synchronous engine call and are immutable. The HTTP adapter and CLI allocate/read them before invoking the engine and release after return. Error enums distinguish invalid input, duplicate name, missing doc/version, busy, limit, allocation failure, I/O, integrity and recovery-required. Avoid returning an ambiguous integer that might be both an ID and an error. An HTTP response owns its serialized body until libmicrohttpd finishes sending or copies it.

---

# 12. Complete flows, coding and build rules

## 12.1 Import/update orchestration (one mutation)

The following is the actual integration order; individual helpers implement the earlier sections.

```text
engine_import(request):
    try acquire mutation_lock; if busy return BUSY
    validate active name or target ID, size and version/catalog limits
    calculate whole-input SHA-256
    if update and latest digest+length equal:
        restore/compare exact bytes; if equal return UNCHANGED
    if no eligible patterns:
        plan = whitespace_chunk(input)
    else:
        matches = parallel_ac(input, immutable_live_index)
        if no matches: plan = whitespace_chunk(input)
        else: plan = cost_dp(input_length, matches)
    validate complete non-overlapping span coverage
    hash/verify all plan entries with id=0 in parallel batches
    in input order:
        keep selected AC IDs
        resolve new spans against committed and pending exact hash indexes
        stage each truly new unique payload once, assign planned IDs
    construct manifest and future refcounts
    validate limits, allocate private staged metadata, encode event
    if live eligible membership changes: build candidate AC from future set
    take repo write lock (all workers completed)
    reserve live catalog/table capacity before durable writes
    append staged chunk records; fsync chunk file if changed
    append checksummed CREATE/ADD event; fsync catalog
    publish prepared metadata and refcounts; swap candidate index if needed
    release repo lock
    collect timings and physical growth, publish result
    release mutation_lock and free temporary resources
```

On precommit errors free all staged allocations; no version is published. On uncertain persistent I/O failure set recovery-required as specified in Section 6. Do not hold a writer lock during worker execution or rebuild preparation. During preparation, no other mutation exists and query readers see immutable committed state. If `engine_create` or `engine_add_version` is called directly with a user-supplied buffer, the caller must not modify it while the call runs.

## 12.2 Restore and deletion flows

Restore takes repository read lock, verifies active document and version, allocates exact output length, resolves each chunk ID through the metadata array, performs positional reads, verifies full digest and length, releases lock, then writes/downloads the owned result. CLI export must not overwrite repository files or user input by default; refuse an existing output unless the user explicitly opts in, and use a destination outside the repository. HTTP returns raw bytes. Never reconstruct by joining displayed words/spaces.

Delete and reclaim use Section 8 exactly: prepare a tombstone and future AC, persist tombstone first, then publish reference-count changes. Reclaim only when all worker batches are finished and readers excluded. No physical rewriting on ordinary deletion. No per-version deletion or document undelete in core.

## 12.3 Coding standards (keep the code readable)

- Use C11, straightforward functions, `snake_case`, descriptive names, and one responsibility per function. Keep public declarations in the relevant header, with include guards. Use typed structs, not a maze of `void *` casts except a necessary generic array helper, task callback, or pthread entry point.
- Comments explain *why*, ownership, byte ranges, concurrency invariants and serialization assumptions. Avoid a comment for every assignment/loop. Do not use enormous generated comment banners. Examples: `/* Publish only after the catalog is synced. */` and `/* Report matches owned by this region only. */` are useful. `/* increment i */` is not.
- Prefer small explicit loops over macros that hide control flow. Check return values for allocation, file operations, Pthreads, semaphores, OpenSSL and HTTP functions. Avoid unchecked `strcpy`, `sprintf`, stack VLAs for input-sized arrays, repeated whole-buffer copies, and unbounded recursion in tries.
- Use `goto cleanup` where a function owns several resources and a single error exit is clearer than repeating frees. Initialize pointers/FDs; close only valid descriptors. Preserve the primary error. Do not free a buffer still borrowed by workers or HTTP.
- Use `size_t` for lengths/indexing, fixed-width fields on disk, checked overflow for allocation and offsets. Use `CLOCK_MONOTONIC` for timing; wall-clock timestamps are metadata only. No race-prone global scratch buffer. Keep error messages actionable.
- No Python or C++ in the project engine, algorithms, tests, or benchmark generator. Shell commands and a Makefile are build tooling; HTML/CSS/JS are presentation only. Dependencies are ordinary C libraries. Don't use databases to implement the required structures.

## 12.4 Linux / WSL build and run

Use Ubuntu under WSL if developing on Windows. Keep the source/repository under the Linux home directory for persistence tests. Install packages in the Linux environment:

```bash
sudo apt update
sudo apt install build-essential pkg-config libssl-dev libmicrohttpd-dev libcjson-dev
```

Makefile must support `make`, `make test`, `make sanitize`, `make bench`, `make clean`. Use a release and a debug/sanitizer build in distinct build directories (do not mix objects). Suggested compiler flags:

```make
CC := gcc
CPPFLAGS += -I. -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -pthread
LDLIBS += -pthread -lcrypto
# For server executable only:
# use pkg-config --cflags/--libs libmicrohttpd libcjson
# or the distro-equivalent package names, validated during setup.
```

Add `-O2` for release benchmarking, `-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer` for sanitizer builds, with sanitizer flags at link time as well. ThreadSanitizer is a separate build (`-fsanitize=thread`), not combined with ASan. Use strict warnings; fix project warnings before release. Make sure test/benchmark binaries need not link the HTTP adapter. Confirm actual installed pkg-config names and API versions on the development machine; no dependency version is assumed installed. Add a clear missing-library build error.

Proposed CLI commands (each command opens the chosen repository exclusively, runs, then closes unless serving):

```bash
make
./build/textvault --repo ./repository init
./build/textvault --repo ./repository create OS_Notes.txt ./samples/os_v1.txt
./build/textvault --repo ./repository --workers 4 add-version 1 ./samples/os_v2.txt
./build/textvault --repo ./repository list
./build/textvault --repo ./repository history 1
./build/textvault --repo ./repository restore 1 1 ./restored_v1.txt
./build/textvault --repo ./repository verify
./build/textvault --repo ./repository stats
./build/textvault --repo ./repository delete 1 --yes
./build/textvault --repo ./repository reclaim --yes
./build/textvault --repo ./repository --workers 4 serve --port 8080
```

The `samples/` path in commands is an illustrative location for user-created demo input files, not a committed source module. CLI and server must not independently access the same repository while the server holds `repo.lock`; use the web UI or stop the server first. Run the server from the project root so the static assets resolve from `frontend/`. Implement orderly shutdown on Ctrl+C: stop accepting requests, finish/wait for active mutation and readers, stop/join worker threads, close descriptors and release lock. Signal handler should only set a `sig_atomic_t` flag or use a safe wake mechanism, not call complex cleanup functions directly.

---

# 13. Evaluation, testing, research grounding and EL deliverables

## 13.1 Storage metrics (define them before implementing charts)

Let:

- `L`: sum of original byte lengths of **all active retained versions** (not just latest versions, not repeated unchanged uploads).
- `U`: sum of unique payload lengths for chunks with live refs.
- `P`: sum of payload lengths for all physically present chunk records, including dead ones.
- `D`: actual length in bytes of `chunks.dat` plus `catalog.dat` from `stat`.
- `G`: sum of `48 + length` for physical chunks with zero refs. This is reclaimable chunk-file length, not catalog metadata.

Report both:

```text
Payload saving (%) = 100 * (L - U) / L
Net repository saving (%) = 100 * (L - D) / L
```

For L=0, show `N/A`, not division by zero. Net saving may be negative because headers/manifests, dead data and catalog history cost space. Display that honestly. `D` measures file lengths, not filesystem block allocation; optionally also report `stat.st_blocks * 512` as separately labeled allocated disk bytes. Do not include original uploaded files, temporary benchmarks or source files in D. During compaction report transient space separately. Display index RAM separately from disk size. Whole-file no-op imports do not increase L. For each import record actual before/after D, new payload bytes, manifest refs, reused bytes and stage timings. For a version map, distinguish logical content size, unique referenced payload and global live-reference sharing from the actual historical physical bytes added (the latter only known for measured operations in core).

## 13.2 Experiments: DSA

Build `bench/dataset.c` to generate deterministic text and revision sequences in C, with a fixed seed. Include natural text samples (notes, public text or your own generated prose) and controlled variations. Use the same document IDs, revision sequence, chunk caps, hashing, record overhead and commit policy for dedup methods. Each configuration starts from a fresh repository. Full-copy baseline stores every retained original version as a file; count its actual data bytes and state whether baseline metadata is included. Use identical no-op/revision rules. Do not use tiny teaching strings to claim practical savings.

| Baseline/method | Purpose |
|---|---|
| Full copies | Reference storage cost with no content sharing |
| Whole-file exact dedup | Optional baseline showing limits of whole-file matching |
| Fixed-size 256-byte chunking + SHA | Boundary-shift baseline |
| Whitespace-aware chunking + SHA | Simple text chunker baseline |
| AC + greedy + SHA | Isolate benefit of repository matching |
| AC + cost-aware DP + SHA | Final method and benefit of cost-aware selection |

Run workloads: append, insertion near start, single edit within chunk, paragraph removal, reorder, revert old content, repeated paragraphs, cross-document boilerplate, mostly unique text, many tiny gaps, and repeated patterns causing many candidate matches. Include small files, long files, CRLF, UTF-8, empty files and no trailing newline. Measure actual byte footprint (including metadata), reused payload, number of new chunks, reference counts, matching time, optimizer time, full ingest time, restore time and exact reconstruction. Report when a method reaches a cap, rather than quietly changing the workload.

For AC specifically compare serial multi-pattern matching against a naive reference matcher (small sizes; KMP/independent search optional) to demonstrate correct matches and scan complexity. For DP compare greedy, maximum-reuse teaching DP and cost-aware DP; check deque DP against bounded brute-force oracle. The teaching DP may reuse more payload while consuming more total estimated storage. Use the cost model and observed bytes to explain the difference. A maximum-reuse solution is not automatically the cheapest.

## 13.3 Experiments: OS

Run matching and hashing with 1, 2, 4 and optionally 8 workers. Use a true direct serial execution as an additional baseline, not only a one-worker pool with synchronization overhead. Use the exact same algorithms/configuration and starting repository snapshot for each run. Record warm/cold-cache conditions where practical, CPU logical core count, OS/WSL environment, compiler flags, worker count and input size. Repeat at least five times for the main comparison and report median plus spread; keep identical `fsync`/durability policy across modes. Measure startup/rebuild separately but include rebuild in end-to-end ingestion time when it is required. Never benchmark the UI/HTTP overhead as if it were algorithm time.

```text
Speedup(W) = T_serial / T_W
Efficiency(W) = Speedup(W) / W
Throughput = input bytes / end-to-end elapsed seconds
```

Timing breakdown: input read, whole SHA/no-op check, AC match, merge, optimizer, new-span hash and verification, final staging, AC rebuild preparation, physical write/sync, catalog commit/sync, publication. Count region overlaps, task count, queue occupancy, candidate count, exact hash hits and collision comparisons. Record allocated capacity of AC arrays and peak RSS (`getrusage`; Linux `ru_maxrss` is KiB, process lifetime peak, so use separate processes for fair peak comparisons). DP and buffers must be included in memory discussion. Optional mmap experiment uses stable input files and compares read, elapsed time and faults. Optional LRU test compares restore performance with and without cache under the same OS-cache conditions.

Threads will not necessarily improve small imports. If the serial DP, index rebuild, filesystem sync or memory bandwidth dominates, Amdahl's law limits overall speedup. Report this as a finding. Demonstrate producer-consumer behavior and the race-prevention scenario with controlled tasks. Compare serial and parallel output manifests and restored bytes, not only execution time.

## 13.4 Scaling experiment

Run increasing revisions (e.g. 10, 50, 100, 500) with controlled edit rates, starting with small enough documents that the bounded dictionary can hold the planned history, and increase independent document count separately. Track live unique bytes, total refs, AC states/edges, rebuild time, peak memory and physical footprint. Stop at configured caps and record why; do not claim internet-scale support. A version that reuses all existing chunks should add only catalog overhead/references and should not rebuild AC. Deletion may reduce eligible dictionary size; compaction removes dead physical records without changing surviving IDs. Include a mostly-unique workload where deduplication is unhelpful.

## 13.5 Required test matrix

| Area | Required tests / pass condition |
|---|---|
| Chunker | All bytes covered once, empty/tail/no-whitespace/CRLF/UTF-8; max size enforced |
| AC trie | Shared prefixes, suffix outputs (`he`, `she`, `his`, `hers`), overlapping matches, binary-byte values, no matches |
| AC parallel | Every cross-region pattern reported once; sorted match tuples equal serial reference for varied region sizes and worker counts |
| Optimizer | Greedy counterexample; middle-fragment overhead; bounded brute-force oracle equals deque DP cost and deterministic choice; exact coverage |
| SHA/table | Known SHA-256 vectors, forced bucket collisions, forced same-digest candidate test with distinct byte strings via test-only injection, resize, deletion of name key |
| New-span duplicates | Two workers miss identical input spans; owner stores one unique record; repeated IDs preserved |
| Version model | Create, unchanged, update, A->B->A, distinct docs same content, reorder, duplicate name, invalid version, empty version |
| Restore | Every retained version compared byte-for-byte with original using `memcmp`/`cmp`; whole digest verified; repeat after restart |
| Delete | Shared chunk survives; zero refs removed from live AC; old versions invisible; new same name gets new ID; refcounts equal occurrence scan |
| Reclaim | Physical bytes decrease by expected dead record sizes; IDs remain stable, surviving offsets updated; replay deleted history still works |
| Recovery | Kill child after chunks append/before catalog, truncated tail, complete orphan, after durable catalog before publish, compaction before/after rename; valid committed versions survive or ambiguous operation resolved on restart |
| Corruption | Full invalid record checksum/digest or missing live chunk reference fails closed, no silent repair |
| Concurrency | Saturated ring, more tasks than capacity, idle shutdown, worker errors, simultaneous read and import/delete, busy concurrent mutation, no race reports |
| Limits | Too-large input, max matches/index limit, invalid IDs/names, catalog/ID limits; no incomplete version visible |
| UI | Real upload/version/restore/delete/reclaim APIs, displayed stats equal backend, graph matches manifest, errors visible, names/text escaped, no fake data |

Use `fork()` in C recovery tests to run a child with deterministic test-only failpoints, terminate at chosen boundaries, then reopen the same temporary repository in the parent. Do not expose failpoints in normal production UI. Use fresh test directories under `mkdtemp`, close file handles and clean only test-owned paths. Process termination tests validate those scenarios, not guaranteed device-level crash durability. Use ASan/UBSan for memory and bounds, separate TSan where supported for concurrency, and inspect failures rather than suppressing project warnings.

## 13.6 Research references and what we adopt

These are foundations and inspiration, not claims that our exact combination is new or has published performance. The project adapts the ideas to a small, byte-exact text repository. Do not copy implementations blindly.

1. A. V. Aho and M. J. Corasick, *Efficient String Matching: An Aid to Bibliographic Search*, Communications of the ACM, 1975. DOI: [10.1145/360825.360855](https://doi.org/10.1145/360825.360855). Foundation for multi-pattern trie/automaton matching in one scan.
2. A. Tridgell and P. Mackerras, *The rsync algorithm*, ANU technical report, 1996. [Original report](https://rsync.samba.org/tech_report/). Motivation for rediscovering stored blocks at different offsets. Our variable-length matcher uses AC rather than rsync's rolling checksum.
3. S. Quinlan and S. Dorward, *Venti: A New Approach to Archival Data Storage*, FAST 2002. [USENIX paper](https://www.usenix.org/conference/fast-02/venti-new-approach-archival-data-storage). Content-based identity, immutable sharing and deduplication. Our IDs remain numeric and exact-byte verification is explicit.
4. C. Bienia and colleagues, PARSEC dedup benchmark discussion, [Princeton technical report/dissertation](https://www.cs.princeton.edu/techreports/2010/890.pdf). Inspiration for parallel stages and separating computation from ordered output; our reusable pool/ownership model is simpler.
5. N. Elias et al., *DedupSearch: Two-Phase Deduplication Aware Keyword Search*, FAST 2022. [USENIX paper](https://www.usenix.org/conference/fast22/presentation/elias). Explains separation of physical chunks from logical file occurrences and the challenge of search across chunk boundaries. Relevant to provenance and optional search, not an algorithm we implement in core.
6. W. Xia et al., *FastCDC: A Fast and Efficient Content-Defined Chunking Approach for Data Deduplication*, USENIX ATC 2016. [Paper page](https://www.usenix.org/conference/atc16/technical-sessions/presentation/xia). Background for the boundary-shift problem and the alternative we deliberately do not adopt.

Engineering references: [OpenSSL EVP digest API](https://docs.openssl.org/3.0/man3/EVP_DigestInit/), [pread](https://man7.org/linux/man-pages/man2/pread.2.html), [fsync](https://man7.org/linux/man-pages/man2/fsync.2.html), [rename](https://man7.org/linux/man-pages/man2/rename.2.html), [mmap](https://man7.org/linux/man-pages/man2/mmap.2.html), [Pthreads](https://man7.org/linux/man-pages/man7/pthreads.7.html), [GNU libmicrohttpd manual](https://www.gnu.org/software/libmicrohttpd/manual/libmicrohttpd.html), [cJSON](https://github.com/DaveGamble/cJSON). Use installed library headers as the exact build-time API contract.

## 13.7 Syllabus alignment and final deliverables

Based on the provided CS-II-YEAR-SCHEME-SYLLABUS(1).pdf, printed pages 11-14 (DSA) and 20-21 (OS), corresponding to PDF pages 21-24 and 30-31. DSA EL encourages an advanced structure/algorithm beyond the syllabus. Aho-Corasick is an advanced string-matching automaton built from tries, graph-like links and BFS; cost-aware DP is another substantial algorithmic component. Confirm the faculty accepts this as the advanced DSA EL focus; no need to add an unrelated skip list.

| DSA | OS |
|---|---|
| Tries, failure/output links, BFS queues | Real Pthreads and multicore regional matching |
| Dynamic programming, implicit DAG shortest path, monotonic deque | Bounded producer-consumer ring, semaphores, mutexes, condition barrier |
| Hash tables and collision chains | Shared immutable data, critical sections, publication safety |
| Dynamic arrays, ordered manifests, reference counts | File descriptors, positional reads, write/fsync, restart and recovery |
| Complexity/space analysis, exact lookup and version queries | Worker scaling, timing, resource utilization, compaction |
| Optional reverse index / LRU | Optional mmap and application LRU experiment (not kernel paging) |

Deliver a working C repository, working browser dashboard, build commands, deterministic test suite, experiment CSV/JSON and two focused EL reports based on the same system. DSA report emphasizes AC, DP, deque, hash/array invariants and measured comparisons. OS report emphasizes synchronization correctness, thread scheduling overhead, parallel speedup, I/O, persistence and resource limits. Demonstrate a real upload, edited revision, cross-document shared chunks, old-version restore, delete-one-document, reclaim space, restart and performance results.

Claim of originality: the algorithms themselves are established; the student contribution is their implementation and evaluation together as a repository-aware exact deduplication and versioning engine. Novelty beyond existing systems has not been established. Storage and speed improvements must be measured, not promised.

---

# 14. Actual phase-by-phase implementation plan

Follow this order. Each phase must build and pass its tests before advancing. Do not start the frontend before the engine's core works. The plan is deliberately phased so a smaller coding model or a third-semester team can implement modules independently without rewriting the architecture.

## Phase 0 - Project skeleton, contracts and toolchain

**Files:** `README.md`, `Makefile`, `.gitignore`, `config.h`, `types.h`, `main.c`, `docs/IMPLEMENTATION_PLAN.md`, `tests/test_main.c`.

1. Create the exact folder structure in Section 11 (only real implemented files initially; don't fill modules with meaningless stubs).
2. Install C toolchain and libraries. Verify GCC, OpenSSL, Pthreads and HTTP/JSON dependencies. Confirm build with a minimal program; server libraries can be linked only when frontend begins.
3. Define constants, error enum, IDs, Span, Match, ByteBuf and clear ownership conventions. Set up `make`, `make test`, `make sanitize` with separate objects.
4. Create deterministic test harness using ordinary C assertions or explicit failure helpers. Tests return nonzero on failure and report which case failed.

**Gate:** clean build, trivial test passes; no Python/Node/C++ dependency; source layout and compile flags confirmed. Commit the skeleton.

## Phase 1 - DSA foundations and sequential bootstrap chunking

**Files:** `dsa/vector.c/.h`, `dsa/queue.c/.h`, `dsa/chunker.c/.h`, `dsa/sha256.c/.h`, `dsa/hash_table.c/.h`, `dsa/chunk_table.c/.h`, `tests/test_dsa.c`.

1. Implement checked array growth. Add plain ring and index deque operations. Test full/empty/wraparound, queue order, front/back and capacity.
2. Implement initial whitespace-aware chunker and fixed-size baseline as pure functions. Verify complete byte coverage, max length, and deterministic boundaries for repeated calls.
3. Implement SHA-256 wrapper via EVP and test known vectors. Build separate-chaining table with resize, lookup iterator, remove and cleanup. Test collision chains and duplicate candidates.
4. Implement the ID metadata array, refcount helpers with checked increments/decrements, and physical/live metrics. Add fake in-memory chunks in tests; do not write persistent bytes yet.

**Gate:** all DSA primitive tests and ASan/UBSan pass; exact SHA vectors match; no memory leaks or pointer invalidation across vector growth. This phase is independently explainable in a DSA review.

## Phase 2 - Persistent storage, versioning and simple hash dedup

**Files:** `os/binary_io.c/.h`, `os/input.c/.h`, `os/storage.c/.h`, `os/catalog_log.c/.h`, `dsa/catalog.c/.h`, `engine.c/.h`, `tests/test_storage.c`, `tests/test_engine.c`, extend `main.c`.

1. Implement LE serialization, exact read/write, repository lock, file headers and framed chunk append/read. Test exact offsets using the two-chunk fixture in Section 6.
2. Implement catalog arrays and name lookup. Encode CREATE/ADD events and checksums. Add replay and refcount reconstruction; load only valid committed data.
3. Implement sequential engine create/add/restore with the initial chunker, exact SHA lookup and pending-table dedup. Use ordered commit protocol; implement unchanged latest detection and version limits. No AC yet.
4. Add CLI `init`, `create`, `add-version`, `list`, `history`, `restore`, `stats`, `verify`. Reopen between commands to validate persistence. Ensure old versions stay available.
5. Add basic recovery of incomplete tails and complete orphans. Test normal restart, invalid record checksums and missing references. Use clean test directories.

**Gate:** a document and several versions survive closing/reopening; duplicate chunks occupy one physical record; every restore passes byte comparison. Empty file and repeated occurrences work. A precommit failure cannot expose half a version. This is the minimum useful product before advanced matching.

## Phase 3 - Aho-Corasick implementation and repository-aware matching

**Files:** `dsa/aho_corasick.c/.h`, `dsa/optimizer.c/.h` (greedy only initially), extend engine and DSA/engine tests.

1. Implement sparse trie with contiguous arrays and adjacency links; test shared-prefix insertion and terminal IDs/lengths.
2. Build failure and output links using BFS queue. Verify suffix output fixture `ushers`, and all overlapping matches against a naive reference matcher over random small dictionaries/text.
3. Implement serial region scanning and match result collection. No threading yet. Build AC from all eligible live physical chunks on startup; prepare replacement index before committing if membership changes. Check index/match caps and deterministic ascending-ID insertion.
4. Implement greedy selector: at each position choose longest existing match, otherwise accumulate uncovered bytes and split the gaps with the initial chunker. Tie by ID. Keep greedy as a benchmark baseline. Integrate AC into imports without pre-splitting new input.
5. Test shifted input, reordering, reversion to older chunks, cross-document matching, and small fragments. SHA exact lookup still runs for all new spans. Rebuild only on eligible membership changes.

**Gate:** a prefix insertion no longer invalidates all old chunk matches; reversion can reuse old historical chunks; no-match and zero-length paths still work. AC results match the reference oracle, and every committed version restores exactly. Record index state count and initial timings.

## Phase 4 - Cost-aware dynamic programming

**Files:** extend `dsa/optimizer.c/.h`, `dsa/queue.c/.h`, `tests/test_dsa.c`, `tests/test_engine.c` and integration.

1. Implement grouping by starting position (`head` and `next`). Add simple max-reuse DP and reconstruct decisions; use tiny examples to understand it.
2. Implement bounded cost DP with H=48, R=4 and all new lengths 1..MAX as a test oracle. Verify middle-chunk overhead example and overlapping greedy counterexample.
3. Implement monotonic-deque optimization exactly as Section 5. Tie-break deterministically. Check optimal estimated cost against brute-force oracle across deterministic random fixtures, all edge cases and realistic chunk lengths.
4. Use cost DP as the final default when matches exist. Do not resplit DP spans. Run hash dedup after selection and report estimated versus actual storage for experiments. Retain max-reuse/greedy only as teaching/benchmark modes.
5. Add instrumentation for optimizer time, candidate count, and selected spans. Measure memory for large bounded input, reject limit failure cleanly.

**Gate:** optimized DP matches oracle minimum cost and valid reconstruction; actual manifests are complete and byte-exact; greedy and DP can be compared on the same workload. No hidden quadratic scan in the final optimizer.

## Phase 5 - OS worker pool and parallel matching/hash verification

**Files:** `os/thread_pool.c/.h`, `os/parallel.c/.h`, `os/metrics.c/.h`, `tests/test_parallel.c`, extend engine and CLI.

1. Build reusable Pthread pool over DSA circular queue, `empty/full` semaphores, queue mutex, pending counter and condition variable. Test batches exceeding queue capacity, idle wait, STOP tasks, clean shutdown and errors.
2. Implement AC regional tasks and overlap using maximum pattern length. Each task owns its result vector; add atomic cap/cancel handling. Compare exact tuples to serial mode across random region sizes and workers, including matches that cross boundaries.
3. Implement parallel hash batches and immutable exact-table verification using positional reads. Preserve span order through per-task result slots. Keep the final pending-table decision with the owner. Test duplicate misses across different workers.
4. Integrate mutation mutex, repository rwlock and status lock. Never hold the repository write lock while waiting for workers. Implement one mutation at a time; queries see only committed states. Ensure input and AC remain alive until batch completion.
5. Add `--workers` and serial baseline settings, stage timers and queue counters. Run ASan/UBSan and separate race checks. Measure 1/2/4 workers without assuming speedup.

**Gate:** serial and parallel runs yield identical match sets, deterministic selected chunk IDs for the same starting repository, and exact restored bytes; no duplicate physical writes under simultaneous misses; no deadlock under queue saturation; no observed project races in supported tests. This is the central OS EL phase.

## Phase 6 - Deletion, compaction and robust persistence

**Files:** extend `os/storage.c`, `os/catalog_log.c`, `dsa/catalog.c`, `dsa/chunk_table.c`, `engine.c`, `tests/test_recovery.c`, `tests/test_engine.c`.

1. Add DELETE event, reference count decrements per occurrence, name removal and inactive slots. Prepare new eligible AC only when a live pattern becomes dead. Add CLI delete confirmation and no-ID-reuse checks.
2. Add logical/physical/reclaimable metrics and compaction command. Copy only live records to temp, preserve stable IDs/high-water floor, sync and atomically replace, rebuild physical metadata/hash table, keep AC unchanged when eligible set unchanged.
3. Reopen after deletion and compaction; ensure deleted historical refs are not validated as live during replay. Confirm all surviving versions restore exactly.
4. Add controlled crash/failpoint tests for append, commit, delete and compaction. Check full corrupt record handling and incomplete tail recovery. Fail closed on ambiguous I/O errors.
5. Add `verify` full restore audit and ensure refcounts equal active occurrence scans. Test catalog limits and reserved deletion space. Clean transient files safely.

**Gate:** deleting one of two sharing documents does not harm the other; `refs=0` chunks are reported reclaimable, then physical file length decreases by expected records; IDs/offsets and restart semantics are correct. All recovery tests pass. No secure deletion claims.

## Phase 7 - HTTP adapter and frontend

**Files:** `frontend/server.c/.h`, `index.html`, `style.css`, `app.js`, update `main.c`, `Makefile`, `docs/API.md`.

1. Build C HTTP server bound to loopback, static allowlist and JSON response helpers. Verify dependency flags and `GET /api/stats` against real engine data.
2. Implement document list/create/add-version/history/map/download routes. Raw upload body, request-context cleanup, caps, status errors and safe name handling. Test empty upload and invalid IDs. Test restore response byte equality using `curl`/`cmp`.
3. Add compare, chunk metadata/preview/reverse refs, delete and reclaim endpoints. Verify read-lock ownership, active-only visibility and concurrent mutation busy responses. `GET /api/status` must work while matching runs.
4. Build repository dashboard and document/version management UI. Hook upload/revision/download/delete/reclaim to live endpoints; show real errors and confirmations.
5. Draw SVG chunk mapping and stage pipeline with actual data. Add paginated chunk table, reference inspection, logical/physical storage cards and accurate last-operation counters. Handle empty repository and negative net savings. Avoid simulated results.
6. Add performance page for real benchmark data and user-readable stage timing. Validate responsive layout on laptop and test full workflow after restarting server.

**Gate:** end-to-end browser demo without CLI workarounds: create, edit, map shared content, restore old version, delete document, reclaim, inspect actual stats and restart. All processing remains in C. If dependencies are missing, resolve package installation rather than changing to a Python backend.

## Phase 8 - Benchmarks, optional optimizations and final EL documentation

**Files:** `bench/benchmark.c`, `bench/dataset.c/.h`, `os/metrics.c/.h`, `results/`, `docs/ARCHITECTURE.md`, `docs/FILE_FORMAT.md`, `docs/TEST_REPORT.md`, `docs/EL_REPORT.md`, `README.md`.

1. Build deterministic dataset generator and benchmark modes. Run equal-workload comparison of full copies, fixed-size dedup, whitespace dedup, AC+greedy and AC+DP. Store measured CSV/JSON and label all units/conditions.
2. Run true serial and 1/2/4(/8) worker comparison. Profile stage timing and index memory as version count grows. Record cases where threading or DP adds overhead. Measure real disk footprint, not just payload savings.
3. If time permits and profiling justifies it, add mmap comparison; optional LRU or keyword search only after mandatory features are stable. Do not add dynamic AC, skip list, hybrid chunking or a new backend. Document any skipped extension.
4. Run complete tests plus sanitizer builds, verify reproducible demo repository and final screenshots. Document actual limitations and unresolved performance issues. Do not fabricate results or claim the system is production-ready.
5. Finalize concise DSA and OS sections in the report: problem, research grounding, exact structures/algorithms, complexity, OS synchronization/ownership, disk format, experiment method, measurements, deletion/recovery correctness, limitations. Add source references from Section 13.

**Final acceptance checklist**

- [ ] All required core modules written in C, OS and DSA source folders separate.
- [ ] SHA-256 is used, and exact byte comparison establishes content equality.
- [ ] Aho-Corasick matches existing variable-length chunks at arbitrary positions; cost-aware DP chooses valid non-overlapping spans with metadata-aware cost.
- [ ] Every retained version restores byte-for-byte, including across restarts, and unchanged imports do not create versions.
- [ ] Reference-counted deletion retains shared content and explicit compaction reclaims dead chunk records without changing live IDs.
- [ ] Reusable worker pool, bounded queue, synchronization, correct cross-thread boundary matching, and final single-owner dedup are implemented and tested.
- [ ] Frontend calls the C backend, supports file/version operations, visualizes the real mapping and reports real storage/performance metrics.
- [ ] Benchmarks, test reports, known limitations and research references are included; no invented measurements, unnecessary skip list, or unimplemented feature claimed as complete.

**Completion means passing the above tests and demonstrating the working system, not merely generating code for every listed file.**
