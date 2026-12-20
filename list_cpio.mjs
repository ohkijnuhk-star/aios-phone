// list_cpio.mjs — 列出 Android ramdisk (gzip cpio newc) 内容
import fs from 'node:fs';
import zlib from 'node:zlib';

const f = process.argv[2];
const raw = fs.readFileSync(f);
const buf = (raw[0] === 0x1f && raw[1] === 0x8b) ? zlib.gunzipSync(raw) : raw;
console.log('uncompressed size =', buf.length, 'bytes');

let off = 0;
let n = 0;
while (off + 110 <= buf.length && n < 60) {
  const magic = buf.slice(off, off + 6).toString('latin1');
  if (magic !== '070701' && magic !== '070702') { console.log('bad magic at', off, JSON.stringify(magic)); break; }
  const hex = (o, len) => buf.slice(off + o, off + o + len).toString('latin1');
  const ino = parseInt(hex(6, 8), 16);
  const mode = parseInt(hex(14, 8), 16);
  const filesize = parseInt(hex(54, 8), 16);
  const namesize = parseInt(hex(94, 8), 16);
  const name = buf.slice(off + 110, off + 110 + namesize - 1).toString('utf8');
  console.log(
    String(n).padStart(3), String(mode).padStart(8), String(filesize).padStart(10), name.length > 60 ? name.slice(0, 60) + '…' : name
  );
  n++;
  const nameEnd = off + 110 + namesize;
  const dataStart = Math.ceil(nameEnd / 4) * 4;
  off = Math.ceil((dataStart + filesize) / 4) * 4;
  if (name === 'TRAILER!!!') break;
}
console.log('entries =', n, 'final offset =', off, 'total =', buf.length);
