/* Runs codecs.wasm off the page: one instance per worker, one file per instance. Every request is {id, op, ...}, every answer {id, ...}. */
let M, file, win, winAt = -1; const sync = new FileReaderSync(), WIN = 1 << 20;
const readAt = (to, n, at) => { try { let got = 0; while (got < n && at < file.size) { if (winAt < 0 || at < winAt || at >= winAt + win.length) { winAt = Math.floor(at / 65536) * 65536; win = new Uint8Array(sync.readAsArrayBuffer(file.slice(winAt, winAt + WIN))); if (!win.length) break; } const o = at - winAt, k = Math.min(n - got, win.length - o); M.HEAPU8.set(win.subarray(o, o + k), to + got); got += k; at += k; } return got; } catch (e) { return -1; } };
const into = (u8, f) => { const p = M._mem_new(u8.length + 64); M.HEAPU8.set(u8, p); try { return f(p); } finally { M._mem_free(p); } }, str = (s, f) => into(new TextEncoder().encode(s + '\0'), f), copy = (p, n) => M.HEAPU8.slice(p, p + n), F = (p, n) => Array.from(M.HEAPF64.subarray(p >> 3, (p >> 3) + n));
const text = p => { let e = p; while (M.HEAPU8[e]) e++; return new TextDecoder().decode(M.HEAPU8.subarray(p, e)); };
const packet = kinds => { const p = M._in_next(kinds); if (!p) return null; const [track, at, n, pts, dts, dur, key, kind] = F(p, 8); const q = M._in_palette(); return { track, data: copy(at, n), pts, dts, dur, key: !!key, kind, ...(q ? { pal: copy(q, 1024) } : {}) }; };
const drain = (h, out, tr) => { for (;;) { const f = F(M._dec_next(h), 13); if (f[0] === 0) return false; if (f[0] < 0) return true; const pic = f[0] === 1, n = pic ? 0 : f[2] * f[3] * 4, w = f[2], hh = f[3], b = pic ? tr.rgba ? w * hh * 4 : w * hh + 2 * ((w + 1) >> 1) * ((hh + 1) >> 1) : n, d = copy(f[1], f[12] ? b * 2 : b); out.push(pic ? { data: d, deep: f[12], w, h: hh, pts: f[4], full: !!f[5], matrix: f[6], sar: [f[8], f[9]], woven: !!f[7], half: f[10], prim: f[11] } : { data: d, n: w, ch: hh, pts: f[4], rate: f[5] }); } };
let J = null; const decs = {}, open = c => into(c.extra || new Uint8Array(0), x => str(c.dec, s => M._dec_new(s, x, c.extra ? c.extra.length : 0, c.a, c.b, c.tag || 0, c.align || 0, c.bits || 0, c.kbps || 0, c.rgba ? 1 : 0)));
const ops = {
  async init({ wasm }) { M = await Codecs({ instantiateWasm: (im, ok) => { WebAssembly.instantiate(wasm, im).then(r => ok(r.instance || r)); return {}; }, readAt }); return {}; },
  open({ blob, name }) { file = blob; winAt = -1; const n = str(name || '', s => M._in_open(blob.size, s)); if (n < 0) return { bad: n }; const info = JSON.parse(text(M._in_info())); for (const s of info.streams) { s.extra = s.extraSize ? copy(s.extra, s.extraSize) : null; if (s.coverSize) s.cover = copy(s.coverAt, s.coverSize); } return { info }; },
  /* packets, until about `room` bytes are in hand; done when the file has ended */
  read({ room, kinds, want }) { const list = []; let n = 0; while (n < room) { const p = packet(kinds ? 1 : 0); if (!p) return { list, done: true }; if (want && !want.includes(p.track)) continue; list.push(p); n += p.data.length + 64; } return { list, done: false }; },
  seek({ sec }) { return { ok: M._in_seek(sec) >= 0 }; },
  decoder(c) { const h = open(c); if (h < 0) return { bad: h }; if (c.color) M._dec_color(h, c.color[0], c.color[1]); if (c.trc || c.matrix || c.full) M._dec_said(h, c.trc || 0, c.matrix || 0, c.full ? 1 : 0); if (c.late) M._dec_late(h); if (c.weave) M._dec_weave(h, c.weave, c.tff ? 1 : 0); if (c.pal) into(c.pal, p => M._dec_palette(h, p)); decs[h] = c; return { h }; },
  decode({ h, list, end }) { const out = []; let bad = 0; for (const p of list) { const t = into(p.data, x => M._dec_send(h, x, p.data.length, p.pts, p.key ? 1 : 0)); if (t === -11) { drain(h, out, decs[h]); into(p.data, x => M._dec_send(h, x, p.data.length, p.pts, p.key ? 1 : 0)); } else if (t < 0) bad++; drain(h, out, decs[h]); } if (end) { M._dec_send(h, 0, 0, NaN, 0); drain(h, out, decs[h]); M._dec_reset(h); } return { out, bad }; },
  shade({ data, w, h, bits, trc }) { const n = w * h * 3 / 2; return into(new Uint8Array(data.buffer), p => into(new Uint8Array(n), q => { M._shade(p, q, w, h, bits, trc); return { data: copy(q, n) }; })); },
  free({ h }) { M._dec_free(h); delete decs[h]; return {}; },
  /* one sound track from a file, start to end: decoded, trimmed, mixed, and written as MP3, AAC, FLAC, WAV samples, the packets as they are, or only looked at */
  start(a) {
    const r = ops.open(a); if (r.info == null) return r; const list = r.info.streams, i = a.track ?? list.findIndex(s => s.type === 'audio' && s.dec); if (!list[i]) return { bad: -4 };
    const h = a.out.kind === 'copy' ? -1 : M._dec_stream(i); if (a.out.kind !== 'copy' && h < 0) return { bad: h }; const f = r.info.format, begin = Number.isFinite(list[i].start) ? list[i].start : 0;
    J = { i, h, s: list[i], out: a.out, from: a.from || 0, to: a.to ?? Infinity, base: Math.max(0, begin), pos: null, left: [], n: 0, made: 0, open: false, peaks: [], peak: 0, top: 0, pn: 0, per: 0, lead: null, t0: null }; if (h >= 0) decs[h] = {}; return { info: r.info, i };
  },
  step({ room }) { // goes on for about `room` seconds of sound
    const o = J.out, got = []; let sizes = [], done = false, bytes = 0, sound = 0; const add = u => { if (u.length) { got.push(u); bytes += u.length; } }, enc = r => { add(r.out); sizes = sizes.concat(r.sizes); return r; };
    const give = (d, n) => { if (!n) return; J.made += n; if (o.kind === 'look') { if (o.wav) wav(d, n); return; } enc(ops.encode({ data: d, n })); };
    const soft = (m, last) => { if (!J.lim) return give(m.data, m.n); const l = J.lim.push(Array.from({ length: J.toch }, (_, c) => m.data.subarray(c * m.n, c * m.n + m.n)), last), n = l[0].length, d = new Float32Array(n * J.toch); l.forEach((b, c) => d.set(b, c * n)); give(d, n); }; // five speakers in two are louder than one can carry: peaks are eased down, not cut
    const wav = (d, n) => { const c = J.toch, u = new Int16Array(n * c); for (let k = 0; k < c; k++) for (let i = 0; i < n; i++) { const v = d[k * n + i] * 32768; u[i * c + k] = v > 32767 ? 32767 : v < -32768 ? -32768 : v; } add(new Uint8Array(u.buffer)); };
    const ready = (rate, ch) => { // now that the real rate is known
      J.inrate = rate; J.inch = ch; J.per = Math.max(1, Math.round(rate / 50)); const mp3 = o.kind === 0, ok = mp3 ? [48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000] : o.kind === 1 ? [48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000] : null; // AAC above 48 kHz spends its bits on what nobody hears, and fewer players take it
      let to = o.rate || rate; if (ok && !ok.includes(to)) to = to > ok[0] ? (to % 11025 ? 48000 : 44100) : [...ok].reverse().find(v => v >= to); J.toch = Math.min(ch, o.ch || (o.kind === 2 || o.kind === 3 ? 8 : 2)); J.rate = to;
      if (to !== rate || J.toch !== ch) { if (ops.mixer({ rate, ch, torate: to, toch: J.toch }).bad < 0) throw new Error('mix'); J.mix = true; if (ch > 2 && J.toch < ch) J.lim = new Limiter(to, J.toch); } if (o.kind === 'look') return;
      if (mp3) { const top = to >= 32000 ? 320 : to >= 16000 ? 160 : 64; J.kbps = Math.min(top, Math.max(o.kbps / (J.toch === 1 ? 2 : 1), to >= 32000 ? 32 : 8)); J.kbps = (to >= 32000 ? [32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320] : [8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160]).reduce((a, b) => Math.abs(b - J.kbps) < Math.abs(a - J.kbps) ? b : a); } else J.kbps = Math.min(o.kbps || 0, Math.floor(to * 6 * J.toch / 1000)) / (J.toch === 1 ? 2 : 1);
      const e = ops.encoder({ kind: o.kind, rate: to, ch: J.toch, kbps: J.kbps, bits: o.bits }); if (e.per < 0) throw new Error('encoder'); J.per2 = e.per; J.delay = e.delay; J.head = e.head; J.enc = true;
    };
    const pcm = f => {
      const d = new Float32Array(f.data.buffer); if (J.pos == null) { J.first = J.pos = 0; ready(f.rate, f.ch); } if (f.rate !== J.inrate || f.ch !== J.inch) { if (f.ch < J.inch || f.rate !== J.inrate) return; }
      let a = 0, b = f.n; const lo = Math.round(J.from * f.rate) - J.pos, hi = J.to === Infinity ? Infinity : Math.round(J.to * f.rate) - J.pos; J.pos += f.n; a = Math.max(0, lo); b = Math.min(b, hi); if (J.to !== Infinity && hi <= 0) done = true; if (a >= b) return;
      let x = d, n = b - a; if (n !== f.n || f.ch !== J.inch) { x = new Float32Array(n * J.inch); for (let c = 0; c < J.inch; c++) x.set(d.subarray(c * f.n + a, c * f.n + b), c * n); } sound += n / f.rate;
      if (o.kind === 'look') for (let i = 0; i < n; i++) { for (let c = 0; c < J.inch; c++) { const v = Math.abs(x[c * n + i]); if (v > J.peak) J.peak = v; } if (J.peak > J.top) J.top = J.peak; if (++J.pn === J.per) { J.peaks.push(Math.min(255, Math.round(J.peak * 255))); J.peak = 0; J.pn = 0; } }
      if (o.gain > 0 && o.gain !== 1) { if (x === d) x = d.slice(); for (let i = 0; i < x.length; i++) x[i] *= o.gain; } // sound above full scale is turned down as a whole, not cut off
      if (J.mix) soft(ops.mix({ data: x, n })); else give(x, n);
    };
    while (!done && sound < room && bytes < 4e6) {
      const p = M._in_next(0), end = !p; if (end) done = true; else if (M.HEAPF64[p >> 3] !== J.i) continue;
      if (o.kind === 'copy') { if (end) break; const v = F(p, 10), s = v[5] / 90000, t = J.clock ?? 0; J.clock = t + s; J.lead ??= v[8]; if (t + s / 2 < J.from) continue; if (t + s / 2 > J.to + J.lead / J.s.rate) { done = true; break; } J.t0 ??= t; /* what is heard runs that much behind the packets */ let u = copy(v[1], v[2]); add(u); sizes.push(u.length, Math.round(s * J.s.rate)); sound += s; J.made += s; continue; }
      const out = []; if (M._dec_take(J.h, end ? 1 : 0) === -11) { drain(J.h, out, {}); M._dec_take(J.h, end ? 1 : 0); } drain(J.h, out, {}); for (const f of out) if (f.rate) pcm(f);
    }
    let last = null; if (done) { if (J.mix) soft(ops.mix({}), true); if (J.pn) J.peaks.push(Math.min(255, Math.round(J.peak * 255))); if (J.enc) { last = enc(ops.encode({ data: new Float32Array(0), n: 0, end: o.kind === 0 ? 'mp3' : 'yes' })); if (last.head) J.head = last.head; } }
    const all = new Uint8Array(bytes); let q = 0; for (const u of got) { all.set(u, q); q += u.length; } const peaks = J.peaks; J.peaks = [];
    return { out: all, sizes, done, peaks, at: o.kind === 'copy' ? J.clock : J.pos == null ? 0 : J.pos / J.inrate, made: J.made, rate: J.rate, ch: J.toch, inrate: J.inrate, inch: J.inch, kbps: J.kbps, per: J.per2, delay: J.delay, head: done ? J.head : null, tag: last?.tag || null, top: J.top, lead: J.lead || 0, t0: J.t0 || 0, srate: J.s.rate };
  },
  /* kind: 0 MP3, 1 AAC, 2 FLAC, 3 WAV samples */
  encoder({ kind, rate, ch, kbps, bits }) { const per = M._enc_open(kind, rate, ch, kbps || 0, bits || 16); return { per, head: M._enc_headn() ? copy(M._enc_head(), M._enc_headn()) : null, delay: M._enc_delay() }; },
  encode({ data, n, stride, end }) { if (n) into(new Uint8Array(data.buffer, data.byteOffset, data.byteLength), p => M._enc_push(p, n, stride || n)); let tag = null; if (end) M._enc_end(); const k = M._enc_outn(), out = copy(M._enc_out(), k), z = M._enc_sizesn(), p = M._enc_sizes(), sizes = z ? Array.from(M.HEAP32.subarray(p >> 2, (p >> 2) + z * 2)) : []; if (end) { tag = into(new Uint8Array(4096), t => { const m = end === 'mp3' ? M._enc_lametag(t, 4096) : 0; return m > 0 && m <= 4096 ? copy(t, m) : null; }); } return { out, sizes, tag, head: end && M._enc_headn() ? copy(M._enc_head(), M._enc_headn()) : null }; },
  mixer({ rate, ch, torate, toch }) { this.ch = ch; this.toch = toch; this.k = torate / rate; return { bad: M._mix_open(rate, ch, torate, toch) }; },
  mix({ data, n }) { const room = Math.ceil((n || 0) * this.k) + 4096, k = n ? into(new Uint8Array(data.buffer, data.byteOffset, data.byteLength), p => M._mix_push(p, n, n, this.ch, room)) : M._mix_push(0, 0, 0, this.ch, room), out = new Float32Array(k * this.toch), at = M._mix_out() >> 2; for (let c = 0; c < this.toch; c++) out.set(M.HEAPF32.subarray(at + c * room, at + c * room + k), c * k); return { data: out, n: k }; },
};
const moves = o => { const s = new Set(), go = (v, d) => { if (!v || typeof v !== 'object' || d > 4) return; if (ArrayBuffer.isView(v)) { s.add(v.buffer); return; } for (const k in v) go(v[k], d + 1); }; go(o, 0); return [...s]; };
let line = Promise.resolve();
/* Limiter: the page adds the one it uses itself (engine.js) */
onmessage = e => { const { id, op, ...a } = e.data; line = line.then(async () => { try { const r = await ops[op](a); postMessage({ id, ...r }, moves(r)); } catch (x) { postMessage({ id, fault: String(x && x.message || x) }); } }); };
