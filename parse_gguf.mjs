// parse_gguf.mjs — 解析 GGUF 元数据 + 张量表
import fs from 'node:fs';

const f = process.argv[2];
const b = fs.readFileSync(f);
let o = 0;
const s8 = (n) => { const v = b.slice(o, o + n); o += n; return v; };
const u32 = () => { const v = b.readUInt32LE(o); o += 4; return v; };
const u64 = () => { const v = Number(b.readBigUInt64LE(o)); o += 8; return v; };
const str = () => { const n = u64(); const s = b.slice(o, o + n).toString('utf8'); o += n; return s; };

const magic = s8(4).toString('latin1');
const ver = u32();
const nTensor = u64();
const nKV = u64();
console.log('magic=%s version=%d tensors=%d kv=%d', magic, ver, nTensor, nKV);

const TYPES = { 0: 'u8', 1: 'i8', 2: 'u16', 3: 'i16', 4: 'u32', 5: 'i32', 6: 'f32', 7: 'bool', 8: 'str', 9: 'arr', 10: 'u64', 11: 'i64', 12: 'f64' };
function val(t) {
  switch (t) {
    case 0: return s8(1)[0];
    case 1: return b.readInt8(o++);
    case 2: return b.readUInt16LE((o += 2) - 2);
    case 3: return b.readInt16LE((o += 2) - 2);
    case 4: return u32();
    case 5: return b.readInt32LE((o += 4) - 4);
    case 6: return b.readFloatLE((o += 4) - 4);
    case 7: return s8(1)[0] !== 0;
    case 8: return str();
    case 9: { const at = u32(); const n = u64(); const arr = []; for (let i = 0; i < n; i++) arr.push(val(at)); return arr; }
    case 10: return u64();
    case 11: return Number(b.readBigInt64LE((o += 8) - 8));
    case 12: return b.readDoubleLE((o += 8) - 8);
    default: throw new Error('bad type ' + t);
  }
}

const kv = {};
for (let i = 0; i < nKV; i++) {
  const k = str(); const t = u32();
  const v = val(t);
  kv[k] = v;
}

// 打印关键项
const keys = Object.keys(kv);
console.log('\n--- 关键元数据 ---');
for (const k of keys) {
  const v = kv[k];
  if (Array.isArray(v)) {
    if (v.length <= 8) console.log(k, '=', JSON.stringify(v));
    else console.log(k, '= [array len', v.length, ']');
  } else if (typeof v === 'string' && v.length > 120) {
    console.log(k, '= (string len', v.length, ')');
  } else {
    console.log(k, '=', v);
  }
}

// 张量
console.log('\n--- 张量（前 40）---');
const TT = { 0: 'F32', 1: 'F16', 2: 'Q4_0', 3: 'Q4_1', 6: 'Q5_0', 7: 'Q5_1', 8: 'Q8_0', 10: 'Q2_K', 11: 'Q3_K', 12: 'Q4_K', 13: 'Q5_K', 14: 'Q6_K', 15: 'Q8_K', 34: 'TQ1_0', 35: 'TQ2_0', 42: 'Q2_0' };
for (let i = 0; i < nTensor && i < 40; i++) {
  const name = str();
  const nd = u32();
  const dims = [];
  for (let d = 0; d < nd; d++) dims.push(u64());
  const typ = u32();
  const off = u64();
  console.log(String(i).padStart(3), name.padEnd(48), (TT[typ] || typ).padEnd(6), JSON.stringify(dims), 'off=' + off);
}
