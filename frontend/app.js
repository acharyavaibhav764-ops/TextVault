'use strict';

const $ = (id) => document.getElementById(id);

function showError(msg) {
  const b = $('error-banner');
  if (!msg) {
    b.classList.add('hidden');
    b.textContent = '';
    return;
  }
  b.textContent = msg;
  b.classList.remove('hidden');
}

async function apiJson(url, opts = {}) {
  const res = await fetch(url, opts);
  const body = await res.json();
  if (!res.ok || !body.ok) {
    throw new Error(body.error?.message || `HTTP ${res.status}`);
  }
  return body.data;
}

function switchTab(tabName) {
  document.querySelectorAll('.tab-btn').forEach((b) => {
    const active = b.dataset.tab === tabName;
    b.classList.toggle('active', active);
    b.setAttribute('aria-selected', active ? 'true' : 'false');
  });
  document.querySelectorAll('.tab-panel').forEach((p) => {
    p.classList.toggle('active', p.id === `tab-${tabName}`);
  });
  if (tabName === 'chunks') loadAllChunks();
}

async function loadStats() {
  const s = await apiJson('/api/stats');
  const L = s.logical_bytes;
  const U = s.live_unique_bytes;
  $('stat-saved').textContent = L > 0 ? `${((100 * (L - U)) / L).toFixed(1)}%` : 'N/A';
  $('stat-chunks').textContent = String(s.live_chunks);
}

async function loadDocuments() {
  const data = await apiJson('/api/documents?offset=0&limit=200');
  $('doc-count-pill').textContent = `${data.total} doc${data.total === 1 ? '' : 's'}`;
  const tbody = $('docs-tbody');
  tbody.textContent = '';

  for (const d of data.documents) {
    const tr = document.createElement('tr');

    const tdId = document.createElement('td');
    tdId.className = 'mono';
    tdId.textContent = `#${d.id}`;

    const tdName = document.createElement('td');
    tdName.style.fontWeight = '600';
    tdName.textContent = d.name;

    const tdSize = document.createElement('td');
    tdSize.className = 'mono';
    tdSize.textContent = `${d.logical_bytes} B`;

    const tdAct = document.createElement('td');
    tdAct.style.display = 'flex';
    tdAct.style.gap = '6px';

    const btnMap = document.createElement('button');
    btnMap.className = 'btn btn-sm btn-green';
    btnMap.textContent = 'View Map';
    btnMap.addEventListener('click', () => loadMap(d.id, d.name));

    const aDl = document.createElement('a');
    aDl.className = 'btn btn-sm btn-outline';
    aDl.textContent = 'Download';
    aDl.href = `/api/documents/${d.id}/versions/1/download`;

    const btnDel = document.createElement('button');
    btnDel.className = 'btn btn-sm btn-danger';
    btnDel.textContent = 'Delete';
    btnDel.addEventListener('click', () => deleteDoc(d.id, d.name));

    tdAct.append(btnMap, aDl, btnDel);
    tr.append(tdId, tdName, tdSize, tdAct);
    tbody.appendChild(tr);
  }
}

async function loadMap(docId, docName) {
  const vm = await apiJson(`/api/documents/${docId}/versions/1?offset=0&limit=60`);
  $('map-card').classList.remove('hidden');
  $('map-title').textContent = `Chunk Mapping: ${docName} (${vm.chunk_count} parts)`;
  $('chunk-inspector').classList.add('hidden');

  const wrap = $('svg-map-wrap');
  wrap.textContent = '';

  if (vm.chunks.length === 0) {
    const p = document.createElement('div');
    p.style.padding = '16px';
    p.textContent = 'Empty document (0 chunks).';
    wrap.appendChild(p);
    return;
  }

  const distinct = [];
  const seen = new Map();
  for (const c of vm.chunks) {
    if (!seen.has(c.id)) {
      seen.set(c.id, distinct.length);
      distinct.push(c);
    }
  }

  const rowH = 38;
  const pad = 18;
  const rows = Math.max(vm.chunks.length, distinct.length);
  const svgH = pad * 2 + rows * rowH;
  const svgW = 660;

  const ns = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('width', String(svgW));
  svg.setAttribute('height', String(svgH));

  vm.chunks.forEach((c, idx) => {
    const rIdx = seen.get(c.id);
    const y1 = pad + idx * rowH + 14;
    const y2 = pad + rIdx * rowH + 14;
    const line = document.createElementNS(ns, 'path');
    const d = `M 226 ${y1} C 285 ${y1}, 305 ${y2}, 364 ${y2}`;
    line.setAttribute('d', d);
    line.setAttribute('fill', 'none');
    line.setAttribute('stroke', c.refs > 1 ? '#191A23' : '#9CA3AF');
    line.setAttribute('stroke-width', c.refs > 1 ? '2.2' : '1.5');
    if (c.refs <= 1) line.setAttribute('stroke-dasharray', '4 3');
    svg.appendChild(line);
  });

  vm.chunks.forEach((c, idx) => {
    const y = pad + idx * rowH;
    const rect = document.createElementNS(ns, 'rect');
    rect.setAttribute('x', '14');
    rect.setAttribute('y', String(y));
    rect.setAttribute('width', '212');
    rect.setAttribute('height', '28');
    rect.setAttribute('rx', '8');
    rect.setAttribute('fill', '#FFFFFF');
    rect.setAttribute('stroke', '#191A23');
    rect.setAttribute('stroke-width', '1.5');

    const txt = document.createElementNS(ns, 'text');
    txt.setAttribute('x', '24');
    txt.setAttribute('y', String(y + 18));
    txt.setAttribute('font-size', '12');
    txt.setAttribute('font-family', 'monospace');
    txt.setAttribute('fill', '#191A23');
    txt.textContent = `Part ${c.position + 1} -> C${c.id} (${c.length} B)`;

    svg.append(rect, txt);
  });

  distinct.forEach((c, rIdx) => {
    const y = pad + rIdx * rowH;
    const g = document.createElementNS(ns, 'g');
    g.style.cursor = 'pointer';
    g.addEventListener('click', () => inspectChunk(c.id, $('chunk-inspector')));

    const rect = document.createElementNS(ns, 'rect');
    rect.setAttribute('x', '364');
    rect.setAttribute('y', String(y));
    rect.setAttribute('width', '280');
    rect.setAttribute('height', '28');
    rect.setAttribute('rx', '8');
    rect.setAttribute('fill', c.refs > 1 ? '#B9FF66' : '#FFF3C4');
    rect.setAttribute('stroke', '#191A23');
    rect.setAttribute('stroke-width', '1.5');

    const txt = document.createElementNS(ns, 'text');
    txt.setAttribute('x', '374');
    txt.setAttribute('y', String(y + 18));
    txt.setAttribute('font-size', '12');
    txt.setAttribute('font-weight', '600');
    txt.setAttribute('font-family', 'monospace');
    txt.setAttribute('fill', '#191A23');
    txt.textContent = `Chunk #${c.id}: ${c.length} B (${c.refs > 1 ? `shared x${c.refs}` : 'unique'})`;

    g.append(rect, txt);
    svg.appendChild(g);
  });

  wrap.appendChild(svg);
}

async function inspectChunk(chunkId, boxEl) {
  try {
    const [meta, rawRes] = await Promise.all([
      apiJson(`/api/chunks/${chunkId}`),
      fetch(`/api/chunks/${chunkId}/bytes`)
    ]);
    const buf = new Uint8Array(await rawRes.arrayBuffer());
    const preview = new TextDecoder('utf-8', { fatal: false }).decode(buf.slice(0, 320));

    boxEl.classList.remove('hidden');
    boxEl.textContent = `Chunk #${meta.id} (${meta.length} B, used ${meta.refs} time(s))\nSHA-256: ${meta.sha256}\n\n${preview}`;
  } catch (err) {
    showError(err.message);
  }
}

async function loadAllChunks() {
  try {
    showError('');
    const filt = $('chunk-filter').value;
    const data = await apiJson(`/api/chunks?offset=0&limit=200&status=${encodeURIComponent(filt)}`);
    const tbody = $('all-chunks-tbody');
    tbody.textContent = '';

    for (const c of data.chunks) {
      const tr = document.createElement('tr');

      const tdId = document.createElement('td');
      tdId.className = 'mono';
      tdId.style.fontWeight = '700';
      tdId.textContent = `#${c.id}`;

      const tdLen = document.createElement('td');
      tdLen.className = 'mono';
      tdLen.textContent = `${c.length} B`;

      const tdRefs = document.createElement('td');
      tdRefs.className = 'mono';
      tdRefs.textContent = String(c.refs);

      const tdStat = document.createElement('td');
      const pill = document.createElement('span');
      pill.className = `status-pill ${c.live ? 'status-live' : 'status-dead'}`;
      pill.textContent = c.live ? 'live' : 'reclaimable';
      tdStat.appendChild(pill);

      const tdSha = document.createElement('td');
      tdSha.className = 'mono';
      tdSha.textContent = `${c.sha256.slice(0, 16)}...`;

      const tdAct = document.createElement('td');
      if (c.live) {
        const btn = document.createElement('button');
        btn.className = 'btn btn-sm btn-outline';
        btn.textContent = 'Preview';
        btn.addEventListener('click', () => inspectChunk(c.id, $('all-chunk-preview')));
        tdAct.appendChild(btn);
      } else {
        tdAct.textContent = '—';
      }

      tr.append(tdId, tdLen, tdRefs, tdStat, tdSha, tdAct);
      tbody.appendChild(tr);
    }
  } catch (err) {
    showError(err.message);
  }
}

async function deleteDoc(docId, docName) {
  if (!confirm(`Delete "${docName}"?`)) return;
  try {
    showError('');
    await apiJson(`/api/documents/${docId}`, {
      method: 'DELETE',
      headers: { 'X-TextVault-Request': '1' }
    });
    $('map-card').classList.add('hidden');
    await refresh();
  } catch (err) {
    showError(err.message);
  }
}

async function refresh() {
  try {
    showError('');
    await Promise.all([loadStats(), loadDocuments()]);
  } catch (err) {
    showError(err.message);
  }
}

document.querySelectorAll('.tab-btn').forEach((b) => {
  b.addEventListener('click', () => switchTab(b.dataset.tab));
});

$('chunk-filter').addEventListener('change', loadAllChunks);

$('btn-reclaim').addEventListener('click', async () => {
  if (!confirm('Compact chunks.dat to reclaim dead zero-reference chunks?')) return;
  try {
    showError('');
    const d = await apiJson('/api/reclaim', {
      method: 'POST',
      headers: { 'X-TextVault-Request': '1' }
    });
    const box = $('reclaim-msg');
    box.classList.remove('hidden');
    box.textContent = d.noop
      ? 'No dead chunks to reclaim.'
      : `Reclaimed ${d.chunks_removed} chunk(s), freed ${d.bytes_reclaimed} B (${d.before_bytes} B -> ${d.after_bytes} B).`;
    await refresh();
    await loadAllChunks();
  } catch (err) {
    showError(err.message);
  }
});

$('upload-file').addEventListener('change', () => {
  const f = $('upload-file').files[0];
  if (f) {
    $('file-label').textContent = `${f.name} (${f.size} B)`;
    if (!$('upload-name').value) $('upload-name').value = f.name;
  } else {
    $('file-label').textContent = 'Choose a text file to chunk & deduplicate...';
  }
});

$('form-upload').addEventListener('submit', async (ev) => {
  ev.preventDefault();
  const f = $('upload-file').files[0];
  const name = $('upload-name').value.trim();
  if (!f || !name) return;

  try {
    showError('');
    const data = await apiJson(`/api/documents?name=${encodeURIComponent(name)}`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/octet-stream', 'X-TextVault-Request': '1' },
      body: f
    });
    const reused = data.ac_reused_bytes + data.hash_reused_bytes;
    const msg = $('upload-msg');
    msg.classList.remove('hidden');
    msg.textContent =
      `Uploaded "${name}" (${data.input_bytes} B) -> ${data.manifest_refs} chunks ` +
      `(${reused} B reused, ${data.new_unique_payload_bytes} B new)`;

    $('upload-file').value = '';
    $('upload-name').value = '';
    $('file-label').textContent = 'Choose a text file to chunk & deduplicate...';
    await refresh();
    await loadMap(data.document_id, name);
  } catch (err) {
    showError(err.message);
  }
});

refresh();
