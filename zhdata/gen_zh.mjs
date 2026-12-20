// gen_zh.mjs — 生成 AI OS 用的中文数据包 zh.bin
// 输入: hzk16s (8178 个 16x16 点阵单元, GB2312 顺序) + pinyin.txt (mozillazg/pinyin-data)
// 输出: zh.bin
//   header: 'ZHBF' | u32 n_uni | u32 n_py | u32 uni_off | u32 py_off
//   uni 表: n_uni * { u16 unicode, u16 cell }  (按 unicode 升序)
//   py  表: n_py  * { u8 syl_len, syl[..], u8 ncand, u16 cell[ncand] }
import fs from 'node:fs';
import path from 'node:path';

const dir = 'D:\\hermese\\llm-asm-study\\zhdata';
const hzkPath = path.join(dir, 'hzk16s');
const pyPath = path.join(dir, 'pinyin.txt');
const outPath = path.join(dir, 'zh.bin');

const hzk = fs.readFileSync(hzkPath);
const nCell = Math.floor(hzk.length / 32);
console.log('hzk cells:', nCell);

// ---- GB2312 单元 -> unicode ----
const dec = new TextDecoder('gbk');
const uni2cell = new Map();
for (let cell = 0; cell < nCell; cell++) {
  const area = Math.floor(cell / 94) + 0xA1;
  const pos = (cell % 94) + 0xA1;
  const s = dec.decode(Buffer.from([area, pos]));
  if (!s || s.length === 0) continue;
  const cp = s.codePointAt(0);
  if (cp === 0xFFFD || cp > 0xFFFF) continue;
  if (uni2cell.has(cp)) continue;
  uni2cell.set(cp, cell);
}
console.log('uni->cell entries:', uni2cell.size);

// ---- pinyin ----
// 去声调
const TONE = { 'ā':'a','á':'a','ǎ':'a','à':'a','ē':'e','é':'e','ě':'e','è':'e','ī':'i','í':'i','ǐ':'i','ì':'i',
  'ō':'o','ó':'o','ǒ':'o','ò':'o','ū':'u','ú':'u','ǔ':'u','ù':'u','ǖ':'v','ǘ':'v','ǚ':'v','ǜ':'v','ü':'v','ń':'n','ň':'n','ǹ':'n','ḿ':'m' };
const strip = (p) => [...p].map(c => TONE[c] ?? c).join('').toLowerCase().replace(/[^a-z]/g, '');

const pyMap = new Map(); // syl -> [cell,...]
const lines = fs.readFileSync(pyPath, 'utf8').split(/\r?\n/);
for (const line of lines) {
  if (!line || line.startsWith('#')) continue;
  const m = line.match(/^U\+([0-9A-Fa-f]+):\s*([^#]+)/);
  if (!m) continue;
  const cp = parseInt(m[1], 16);
  const cell = uni2cell.get(cp);
  if (cell === undefined) continue;
  for (const raw of m[2].split(',')) {
    const syl = strip(raw.trim());
    if (!syl || syl.length > 12) continue;
    let arr = pyMap.get(syl);
    if (!arr) { arr = []; pyMap.set(syl, arr); }
    if (arr.length < 40 && !arr.includes(cp)) arr.push(cp);
  }
}
console.log('pinyin syllables:', pyMap.size);

// ---- 写出 ----
const uniArr = [...uni2cell.entries()].sort((a, b) => a[0] - b[0]);
const pyArr = [...pyMap.entries()].sort((a, b) => (a[0] < b[0] ? -1 : 1));

const uniBuf = Buffer.alloc(uniArr.length * 4);
uniArr.forEach(([u, c], i) => { uniBuf.writeUInt16LE(u, i * 4); uniBuf.writeUInt16LE(c, i * 4 + 2); });

const pyParts = [];
for (const [syl, cells] of pyArr) {
  const sb = Buffer.from(syl, 'ascii');
  const b = Buffer.alloc(1 + sb.length + 1 + cells.length * 2);
  b[0] = sb.length; sb.copy(b, 1);
  b[1 + sb.length] = cells.length;
  cells.forEach((c, i) => b.writeUInt16LE(c, 1 + sb.length + 1 + i * 2));  // 存 unicode
  pyParts.push(b);
}
const pyBuf = Buffer.concat(pyParts);

const hdr = Buffer.alloc(20);
hdr.write('ZHBF', 0, 'ascii');
hdr.writeUInt32LE(uniArr.length, 4);
hdr.writeUInt32LE(pyArr.length, 8);
hdr.writeUInt32LE(20, 12);
hdr.writeUInt32LE(20 + uniBuf.length, 16);

const out = Buffer.concat([hdr, uniBuf, pyBuf]);
fs.writeFileSync(outPath, out);
console.log('zh.bin:', out.length, 'bytes');
console.log('sample: 中 ->', uni2cell.get(0x4E2D), ' ni ->', (pyMap.get('ni') || []).length, 'cands');

