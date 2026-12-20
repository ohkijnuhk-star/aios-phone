// parse_boot.mjs — 解析 Android boot.img (header v0/v1/v2) 并列出各段偏移
// 用法: node parse_boot.mjs <boot.img>
import fs from 'node:fs';

const f = process.argv[2];
if (!f) { console.error('usage: node parse_boot.mjs <boot.img>'); process.exit(2); }
const b = fs.readFileSync(f);
const u32 = (o) => b.readUInt32LE(o);
const u64 = (o) => Number(b.readBigUInt64LE(o));
const cstr = (o, n) => b.slice(o, o + n).toString('utf8').replace(/\0.*$/, '');

const magic = b.slice(0, 8).toString('latin1');
const kernel_size = u32(8), kernel_addr = u32(12);
const ramdisk_size = u32(16), ramdisk_addr = u32(20);
const second_size = u32(24), second_addr = u32(28);
const tags_addr = u32(32), page_size = u32(36);
const header_version = u32(40), os_version = u32(44);
const name = cstr(48, 16);
const cmdline = cstr(64, 512);
const extra_cmdline = cstr(608, 1024);
const recovery_dtbo_size = u32(1632), recovery_dtbo_offset = u64(1636), header_size = u32(1644);

console.log('magic          =', JSON.stringify(magic));
console.log('kernel   size  =', kernel_size, `(addr 0x${kernel_addr.toString(16)})`);
console.log('ramdisk  size  =', ramdisk_size, `(addr 0x${ramdisk_addr.toString(16)})`);
console.log('second   size  =', second_size);
console.log('page_size      =', page_size, ' header_version =', header_version, ' header_size =', header_size);
console.log('name           =', JSON.stringify(name));
console.log('cmdline        =', JSON.stringify(cmdline.slice(0, 200)));
console.log('extra_cmdline  =', JSON.stringify(extra_cmdline.slice(0, 200)));
console.log('recovery_dtbo  =', recovery_dtbo_size, 'offset', recovery_dtbo_offset);

const P = page_size;
const align = (n) => Math.ceil(n / P) * P;
const kernel_off = P;
const ramdisk_off = kernel_off + align(kernel_size);
const second_off = ramdisk_off + align(ramdisk_size);
const dtbo_off = second_off + align(second_size);
console.log('offsets: kernel', kernel_off, 'ramdisk', ramdisk_off, 'second', second_off, 'recovery_dtbo', dtbo_off);

// 压缩格式识别
const rd = b.slice(ramdisk_off, ramdisk_off + ramdisk_size);
const hex = rd.slice(0, 8).toString('hex');
console.log('ramdisk head hex =', hex);
let comp = 'unknown';
if (rd[0] === 0x1f && rd[1] === 0x8b) comp = 'gzip';
else if (rd[0] === 0x04 && rd[1] === 0x22 && rd[2] === 0x4d && rd[3] === 0x18) comp = 'lz4-legacy';
else if (hex.startsWith('02214c18')) comp = 'lz4';
else if (hex.startsWith('fd377a585a00')) comp = 'xz';
else if (hex.startsWith('5d000000')) comp = 'lzma';
console.log('ramdisk compression =', comp);

// 导出 kernel / ramdisk
const outK = f.replace(/\.img$/, '') + '.kernel';
const outR = f.replace(/\.img$/, '') + '.ramdisk';
fs.writeFileSync(outK, b.slice(kernel_off, kernel_off + kernel_size));
fs.writeFileSync(outR, rd);
console.log('wrote', outK, kernel_size, 'bytes');
console.log('wrote', outR, ramdisk_size, 'bytes');
