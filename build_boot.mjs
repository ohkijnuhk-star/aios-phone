// build_boot.mjs — 造我们自己的 boot.img（原 kernel + 我们的 ramdisk + 干净 cmdline）
// 用法: node build_boot.mjs <原boot.img> <我们的init静态二进制> <输出boot.img>
import fs from 'node:fs';
import zlib from 'node:zlib';

const [src, initPath, outPath] = process.argv.slice(2);
if (!src || !initPath || !outPath) {
  console.error('usage: node build_boot.mjs <boot.img> <init> <out>');
  process.exit(2);
}

const b = fs.readFileSync(src);
const u32 = (o) => b.readUInt32LE(o);
const kernel_size = u32(8), ramdisk_size = u32(16), page_size = u32(36);

const align = (n) => Math.ceil(n / page_size) * page_size;
const kernel_off = page_size;
const ramdisk_off = kernel_off + align(kernel_size);
const kernel = b.slice(kernel_off, kernel_off + kernel_size);

// ---------- newc cpio 构建 ----------
function cpioEntry(name, data, mode, ino, rdevMaj = 0, rdevMin = 0) {
  const namesize = name.length + 1;
  const hdr = Buffer.alloc(110);
  const putHex = (o, v) => hdr.write(v.toString(16).padStart(8, '0'), o, 8, 'latin1');
  hdr.write('070701', 0, 6, 'latin1');
  putHex(6, ino);            // ino
  putHex(14, mode);          // mode
  putHex(22, 0);             // uid
  putHex(30, 0);             // gid
  putHex(38, 1);             // nlink
  putHex(46, 0);             // mtime
  putHex(54, data ? data.length : 0); // filesize
  putHex(62, 0); putHex(70, 0);       // devmajor/minor
  putHex(78, rdevMaj); putHex(86, rdevMin);   // rdevmajor/minor
  putHex(94, namesize);      // namesize
  putHex(102, 0);            // check
  const nameBuf = Buffer.from(name + '\0', 'latin1');
  const out = [hdr, nameBuf];
  let len = 110 + nameBuf.length;
  const pad = (4 - (len % 4)) % 4;
  if (pad) { out.push(Buffer.alloc(pad)); len += pad; }
  if (data) {
    out.push(data);
    len += data.length;
    const pad2 = (4 - (len % 4)) % 4;
    if (pad2) out.push(Buffer.alloc(pad2));
  }
  return Buffer.concat(out);
}

const initBin = fs.readFileSync(initPath);
console.log('init size =', initBin.length);

const chunks = [];
let ino = 1;
const dirMode = 0o040755;
chunks.push(cpioEntry('.', null, dirMode, ino++));
chunks.push(cpioEntry('dev', null, dirMode, ino++));
chunks.push(cpioEntry('proc', null, dirMode, ino++));
chunks.push(cpioEntry('sys', null, dirMode, ino++));
chunks.push(cpioEntry('tmp', null, dirMode, ino++));
/* 设备节点：直接进 cpio（内核 unpack 时 mknod），不依赖 devtmpfs */
chunks.push(cpioEntry('dev/console', null, 0o020600, ino++, 5, 1));
chunks.push(cpioEntry('dev/null',    null, 0o020666, ino++, 1, 3));
chunks.push(cpioEntry('dev/sda17',   null, 0o060600, ino++, 259, 1));  /* 分区>15 → 259:1 */   /* userdata */
chunks.push(cpioEntry('dev/sda13',   null, 0o060600, ino++, 8, 13));   /* system_a */
chunks.push(cpioEntry('dev/sde39',   null, 0o060600, ino++, 259, 25)); /* boot_b   */
const propstub = fs.readFileSync('D:\\hermese\\llm-asm-study\\neon-ternary\\libpropstub.so');
chunks.push(cpioEntry('libpropstub.so', propstub, 0o100644, ino++));
chunks.push(cpioEntry('init', initBin, 0o100755, ino++));
chunks.push(cpioEntry('TRAILER!!!', null, 0, 0));

const cpioData = Buffer.concat(chunks);
const ramdisk = zlib.gzipSync(cpioData, { level: 9 });
console.log('cpio =', cpioData.length, 'bytes;  gzip ramdisk =', ramdisk.length, 'bytes');

// ---------- 新 cmdline ----------
// 去掉 skip_initramfs / root= / dm= — 让内核停在 initramfs 里跑我们的 /init
const newCmdline =
  'androidboot.hardware=qcom androidboot.console=ttyMSM0 console=ttyMSM0,115200n8 ' +
  'msm_rtb.filter=0x237 ehci-hcd.park=3 lpm_levels.sleep_disabled=1 ' +
  'service_locator.enable=1 swiotlb=2048 androidboot.serialno=7b882560';
console.log('cmdline =', newCmdline);

// ---------- 新 header ----------
const headerPage = Buffer.alloc(page_size);
b.slice(0, 1648).copy(headerPage, 0, 0, 1648);   // 复制原 header
headerPage.writeUInt32LE(ramdisk.length, 16);    // ramdisk_size
headerPage.writeUInt32LE(0, 24);                 // second_size
headerPage.writeUInt32LE(0, 1632);               // recovery_dtbo_size
headerPage.writeBigUInt64LE(0n, 1636);           // recovery_dtbo_offset
headerPage.write(newCmdline.slice(0, 511), 64, 'latin1');  // cmdline（后面补 \0）
headerPage.fill(0, 64 + Math.min(newCmdline.length, 511), 576);  // 清掉残留

// ---------- 组装 ----------
const parts = [headerPage];
parts.push(kernel);
parts.push(Buffer.alloc(align(kernel_size) - kernel_size));
parts.push(ramdisk);
const rp = align(ramdisk.length) - ramdisk.length;
if (rp) parts.push(Buffer.alloc(rp));

const img = Buffer.concat(parts);
fs.writeFileSync(outPath, img);
console.log('wrote', outPath, img.length, 'bytes (', (img.length / 1048576).toFixed(2), 'MB )');
console.log('kernel', kernel.length, 'ramdisk', ramdisk.length);



