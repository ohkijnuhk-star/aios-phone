// phone_mcp.mjs — 把一加6T 的 NEON 三值算力暴露成 MCP 工具，给 AI 调用
// 传输：stdio（DSH mcp-client / Claude / Cursor 均可）
// 依赖：adb（真机连接）+ /data/local/tmp/tgemm（三值 GEMM 二进制）

import { spawnSync } from 'node:child_process';
import fs from 'node:fs';

const ADB = 'D:\\hermese\\sandbox\\android\\sdk\\platform-tools\\adb.exe';
const SERIAL = '7b882560';
const REMOTE = '/data/local/tmp/tgemm';
const LOCAL = 'D:\\hermese\\llm-asm-study\\neon-ternary\\tgemm';

function adb(args, timeout = 30000) {
  const r = spawnSync(ADB, ['-s', SERIAL, ...args], { encoding: 'utf8', timeout });
  return { ok: r.status === 0, out: (r.stdout || '').trim(), err: (r.stderr || '').trim(), status: r.status };
}

function sh(cmd, timeout = 60000) {
  return adb(['shell', cmd], timeout);
}

const sleep = (ms) => new Promise(res => setTimeout(res, ms));

const TOOLS = [
  {
    name: 'phone_status',
    description: '查看一加6T(SDM845) 状态：adb 连接、CPU 主频、温度、内存',
    inputSchema: { type: 'object', properties: {} },
  },
  {
    name: 'phone_bench',
    description: '在手机大核上跑三值 GEMM 基准：返回等效带宽 GB/s 与折算 tok/s。B=批大小(1=decode, >1=prefill)，threads 建议 4/8/12',
    inputSchema: {
      type: 'object',
      properties: {
        B: { type: 'number', description: '批大小 1..16，默认 1（decode）', default: 1 },
        threads: { type: 'number', description: '线程数，默认 4', default: 4 },
        pin: { type: 'number', description: '1=绑大核 cpu4-7（默认），0=不绑', default: 1 },
      },
    },
  },
  {
    name: 'phone_deploy',
    description: '把本地最新的 tgemm 二进制推送到手机并 chmod',
    inputSchema: { type: 'object', properties: {} },
  },
];

function callTool(name, args = {}) {
  if (name === 'phone_status') {
    const dev = adb(['devices', '-l']);
    if (!dev.out.includes(SERIAL)) {
      return `设备未连接（adb devices 无 ${SERIAL}）\n${dev.out}\n提示：ApkStart 自己的 adb 可能占着设备句柄，先杀它。`;
    }
    const freq = sh('for i in 4 7; do echo -n "cpu$i="; cat /sys/devices/system/cpu/cpu$i/cpufreq/scaling_cur_freq; done').out;
    const temp = sh('for z in /sys/class/thermal/thermal_zone*; do t=$(cat $z/type 2>/dev/null); v=$(cat $z/temp 2>/dev/null); case "$t" in *gold*|*silver*) echo "$t $v";; esac; done').out;
    const mem = sh('head -3 /proc/meminfo').out;
    return `一加6T (${SERIAL}) 已连接\n\n主频(kHz):\n${freq}\n\n温度:\n${temp}\n\n内存:\n${mem}`;
  }

  if (name === 'phone_deploy') {
    if (!fs.existsSync(LOCAL)) return '本地 tgemm 不存在: ' + LOCAL;
    const p = adb(['push', LOCAL, REMOTE]);
    const c = sh('chmod +x ' + REMOTE);
    const ls = sh('ls -l ' + REMOTE);
    return `push: ${p.out}${p.err ? ' ' + p.err : ''}\n${c.out}\n${ls.out}`;
  }

  if (name === 'phone_bench') {
    const B = Number(args.B ?? 1);
    const threads = Number(args.threads ?? 4);
    const pin = Number(args.pin ?? 1);
    const r = sh(`${REMOTE} ${B} ${threads} ${pin}`, 300000);
    return r.ok ? r.out : `失败: ${r.out}\n${r.err}`;
  }

  throw new Error('unknown tool: ' + name);
}

// ---------------- MCP stdio 循环（换行分隔 JSON-RPC） ----------------
let buf = '';
process.stdin.setEncoding('utf8');
process.stdin.on('data', async (chunk) => {
  buf += chunk;
  let idx;
  while ((idx = buf.indexOf('\n')) >= 0) {
    const line = buf.slice(0, idx).trim();
    buf = buf.slice(idx + 1);
    if (!line) continue;
    let msg;
    try { msg = JSON.parse(line); } catch { continue; }
    if (msg.jsonrpc !== '2.0') continue;
    // 通知（无 id）不回
    if (msg.id === undefined) continue;
    const reply = (result) => process.stdout.write(JSON.stringify({ jsonrpc: '2.0', id: msg.id, result }) + '\n');
    const fail = (code, message) => process.stdout.write(JSON.stringify({ jsonrpc: '2.0', id: msg.id, error: { code, message } }) + '\n');
    try {
      if (msg.method === 'initialize') {
        reply({
          protocolVersion: msg.params?.protocolVersion || '2025-06-18',
          capabilities: { tools: {} },
          serverInfo: { name: 'phone', version: '1.0.0' },
        });
      } else if (msg.method === 'tools/list') {
        reply({ tools: TOOLS });
      } else if (msg.method === 'tools/call') {
        const text = callTool(msg.params?.name, msg.params?.arguments || {});
        reply({ content: [{ type: 'text', text: String(text) }] });
      } else if (msg.method === 'ping') {
        reply({});
      } else {
        fail(-32601, 'method not found: ' + msg.method);
      }
    } catch (e) {
      fail(-32000, String(e && e.message || e));
    }
  }
});
