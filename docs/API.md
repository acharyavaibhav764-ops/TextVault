# TextVault HTTP API Reference

All JSON responses use `{ "ok": true, "data": ... }` or `{ "ok": false, "error": { "code": "...", "message": "..." } }`.
Mutating endpoints (`POST`, `DELETE`) require `X-TextVault-Request: 1` and bind only to loopback (`127.0.0.1`).

## Endpoints

| Method + Path | Input | Response |
|---|---|---|
| `GET /` | none | `frontend/index.html` |
| `GET /style.css`, `GET /app.js` | none | Static assets |
| `GET /api/stats` | none | Repository metrics, AC node/edge/pattern counts, config caps |
| `GET /api/status` | none | Current busy/stage state and last operation timings |
| `GET /api/documents` | `?offset=&limit=&name=` | Active document list (or exact-name lookup) |
| `POST /api/documents?name=...` | Raw `application/octet-stream` body | Creates document + V1, returns `ImportResult` |
| `GET /api/documents/{id}` | none | Active document metadata |
| `GET /api/documents/{id}/versions` | `?offset=&limit=` | Version history list |
| `POST /api/documents/{id}/versions` | Raw `application/octet-stream` body | Adds revision or returns `unchanged: true` |
| `GET /api/documents/{id}/versions/{v}` | `?offset=&limit=` | Paginated version chunk map |
| `GET /api/documents/{id}/versions/{v}/download` | none | Exact restored bytes (`application/octet-stream`) |
| `GET /api/documents/{id}/compare?from=1&to=2` | Version numbers | `shared_ids`, `added_ids`, `removed_ids` |
| `DELETE /api/documents/{id}` | none | Tombstones document and decrements chunk refs |
| `GET /api/chunks` | `?offset=&limit=&status=all\|live\|dead` | Physical chunk metadata |
| `GET /api/chunks/{id}` | none | Live chunk metadata |
| `GET /api/chunks/{id}/bytes` | none | Raw live chunk payload |
| `GET /api/chunks/{id}/refs` | `?offset=&limit=` | Active logical occurrences |
| `POST /api/reclaim` | none | Compacts `chunks.dat`, removing `refs == 0` records |
| `GET /api/benchmarks` | none | Returns `results/benchmarks.json` if present |

