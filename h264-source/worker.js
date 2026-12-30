
/* Runs h264.wasm off the page: one encoder per worker. */
let M; const ops = {
  async init({ wasm }) { M = await H264({ instantiateWasm: (im, ok) => { WebAssembly.instantiate(wasm, im).then(r => ok(r.instance || r)); return {}; } }); return {}; },
  open({ w, h, fps, qp, color, full }) { if (ops.at) M._mem_free(ops.at); ops.at = M._mem_new(w * h * 3 / 2); return { bad: M._enc_open(w, h, fps, qp, ...color, full ? 1 : 0) }; },
  /* a whole I420 picture in another size */
  shrink({ data, w, h, tw, th }) { const n = w * h, m = tw * th, p = M._mem_new(n * 3 / 2 + m * 3 / 2), q = p + n * 3 / 2; M.HEAPU8.set(data, p); M._shrink(p, w, h, q, tw, th, 0); for (const k of [0, 1]) M._shrink(p + n + k * n / 4, w / 2, h / 2, q + m + k * m / 4, tw / 2, th / 2, -0.25); const d = M.HEAPU8.slice(q, q + m * 3 / 2); M._mem_free(p); return { data: d }; },
  picture({ data, ms, key, no }) { M.HEAPU8.set(data, ops.at); const n = M._enc_picture(ops.at, ms, key ? 1 : 0, no || 0); return n < 0 ? { bad: n } : { data: M.HEAPU8.slice(M._enc_out(), M._enc_out() + n) }; }
};
onmessage = async ({ data: { id, op, ...a } }) => { try { const r = await ops[op](a); postMessage({ id, ...r }, r.data ? [r.data.buffer] : []); } catch (e) { postMessage({ id, fault: String(e?.stack || e) }); } };
