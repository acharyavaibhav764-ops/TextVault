# TextVault Binary File Formats (v1)

All multibyte integers are unsigned **little-endian**.

## `chunks.dat`

- **File Header (16 B)**:
  - `0..7`: `"TVCHNK01"`
  - `8..11`: `format_version = 1` (`u32`)
  - `12..15`: `next_chunk_id_floor` (`u32`, >= 1, updated on compaction)
- **Chunk Record (`48 + length` B)**:
  - `0..3`: `"CHK1"`
  - `4..7`: `record_bytes = 48 + length` (`u32`)
  - `8..11`: `chunk_id` (`u32`, nonzero)
  - `12..15`: `length` (`u32`, `1..512`)
  - `16..47`: raw SHA-256 of payload (`32 B`)
  - `48..48+length-1`: exact original payload bytes

## `catalog.dat`

- **File Header (16 B)**:
  - `0..7`: `"TVCAT001"`
  - `8..11`: `format_version = 1` (`u32`)
  - `12..15`: `reserved = 0` (`u32`)
- **Event Record (`28 + payload + 32` B)**:
  - `0..3`: `"CAT1"`
  - `4..7`: `record_bytes` (`u32`)
  - `8..11`: `event_type` (`1=CREATE`, `2=ADD_VERSION`, `3=DELETE`)
  - `12..15`: `doc_id` (`u32`)
  - `16..19`: `version_no` (`u32`, `0` for `DELETE`)
  - `20..27`: `timestamp` (`u64`, UTC seconds)
  - `28..end-33`: event payload
  - `end-32..end-1`: SHA-256 checksum over bytes `0..end-33`

