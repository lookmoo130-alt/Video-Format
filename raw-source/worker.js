/* Runs raw.wasm off the page: one picture per worker. Every request is {id, op, ...}, every answer {id, ...}. */
let M, buf = 0; const text = p => { let e = p; while (M.HEAPU8[e]) e++; return new TextDecoder().decode(M.HEAPU8.subarray(p, e)); };
const ops = {
  async init({ wasm }) { M = await RawModule({ instantiateWasm: (im, ok) => { WebAssembly.instantiate(wasm, im).then(ok); return {}; } }); return {}; },
  open({ blob }) { const n = blob.size, part = 1 << 24, sync = new FileReaderSync(); buf = M._raw_mem(n + 64); if (!buf) throw new Error('memory'); for (let at = 0; at < n; at += part) M.HEAPU8.set(new Uint8Array(sync.readAsArrayBuffer(blob.slice(at, at + part))), buf + at); const bad = M._raw_open(buf, n); if (bad) return { bad }; M._raw_preview(); return { info: JSON.parse(text(M._raw_info())) }; },
  big() { const p = M._raw_big(), n = M._raw_bign(); return { data: M.HEAPU8.slice(p, p + n) }; }, // the largest JPEG inside the file
  unpack() { const bad = M._raw_unpack(); if (!bad) { M._raw_forget(); M._raw_free(buf); buf = 0; } return { bad }; },
  // `look`: what another worker found out about the same picture
  look({ look }) { const p = M._raw_mem(look.length); M.HEAPU8.set(look, p); M._raw_setlook(p); M._raw_free(p); return {}; },
  fit({ p3 }) { const bad = M._raw_fit(p3 ? 1 : 0); if (bad) return { bad }; const n = M._raw_looksize(), p = M._raw_mem(n); M._raw_getlook(p); const look = M.HEAPU8.slice(p, p + n); M._raw_free(p); return { ...JSON.parse(text(M._raw_look())), look }; },
  piece({ x, y, w, h }) { const n = w * h * 4, p = M._raw_mem(n); if (!p) throw new Error('memory'); const bad = M._raw_piece(x, y, w, h, p), data = bad ? null : M.HEAPU8.slice(p, p + n); M._raw_free(p); return { bad, data }; },
};
onmessage = async e => { const { id, op, ...a } = e.data; try { const r = await ops[op](a), move = r.data ? [r.data.buffer] : []; postMessage({ id, ...r }, move); } catch (x) { postMessage({ id, fault: String(x?.message || x) }); } };
