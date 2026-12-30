
/* Runs h264.wasm off the page: one encoder per worker. */
let M; const ops = {
  async init({ wasm }) { M = await H264({ instantiateWasm: (im, ok) => { WebAssembly.instantiate(wasm, im).then(r => ok(r.instance || r)); return {}; } }); return {}; },
  open({ w, h, fps, qp, color, full }) { if (ops.at) M._mem_free(ops.at); ops.at = M._mem_new(w * h * 3 / 2); return { bad: M._enc_open(w, h, fps, qp, ...color, full ? 1 : 0) }; },
  picture({ data, ms, key, no }) { M.HEAPU8.set(data, ops.at); const n = M._enc_picture(ops.at, ms, key ? 1 : 0, no || 0); return n < 0 ? { bad: n } : { data: M.HEAPU8.slice(M._enc_out(), M._enc_out() + n) }; }
};
onmessage = async ({ data: { id, op, ...a } }) => { try { const r = await ops[op](a); postMessage({ id, ...r }, r.data ? [r.data.buffer] : []); } catch (e) { postMessage({ id, fault: String(e?.stack || e) }); } };
