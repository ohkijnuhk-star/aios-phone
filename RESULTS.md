# 一加 6T 手写 NEON 三值 GEMV 原型 —— 实测结果

> 2026-12-20，OnePlus 6T (SDM845, Cortex-A75 @2.803GHz, 无 dotprod)
> 设备序列号 7b882560，Android 10 (API 29)
> 代码：`tgemv.c`（约 200 行 C + NEON intrinsics），NDK r27b clang -O3 -march=armv8.2-a

## 一、内核设计

- 三值权重 **2 bit 打包**，4 trit/byte；每 **64 trit 一组 = 16 字节**
- 组内**步长 16 交错**：byte k 存 trit k / k+16 / k+32 / k+48
  → `(packed >> 2j) & 3` 得到的 16 条 lane 正好对齐 x[16j .. 16j+15]，无需置换
- 内循环（每 64 trit / 16 字节）：
  ```
  ldr  q3, [wp]              // 16B 打包权重
  and  v4, v3, #3            // slot0 索引
  ushr v5, v3, #2 ; and #3   // slot1
  ushr v4, v3, #4 ; and #3   // slot2
  ushr v3, v3, #6            // slot3（高位天然干净，不用再 and）
  tbl  x4                    // 16 项 LUT {0,+1,-1,0} → int8 权重
  ldp  q6,q7 / ldp q5,q6     // x 的 4 段 16B
  smull/smlal x8             // int8×int8 → int16 累加
  sadalp → int32             // 行尾归约
  ```
- **全程基线 NEON**（VTBL + 8bit MAC），**不吃 dotprod / i8mm** —— 正好绕开 SDM845
  那个 `grep -c asimddp → 0` 的硬限制
- 自带标量参考实现，前 8 行逐行比对，`check=OK`

## 二、测量装置（踩过的坑，都已修）

| 坑 | 现象 | 修法 |
|---|---|---|
| 线程每次 run 都 `pthread_create` | 创建开销混进计时，结果偏低 30%+ | 改成**常驻线程**循环跑，`__atomic_fetch_add` 累计字节 |
| `schedutil` 调速器 | 大核只跑 **825.6 MHz**（不是 2.8GHz） | 预热 1s；运行时读 `scaling_cur_freq` 确认 = **2803200 kHz** |
| 没绑核 | 6/8 线程反而比 4 线程慢（掉小核） | `sched_setaffinity` 绑 cpu4-7（需 `_GNU_SOURCE` 才有 `cpu_set_t`） |
| 矩阵太小（4MB） | 怀疑吃到缓存 | 用 32MB 复测，结果一致（8.80 vs 8.77） |
| Android 没有 `-lpthread` | 链接失败 | bionic 的 pthread 在 libc 里，去掉即可 |

## 三、实测数据（32MB 权重矩阵，4096×32768，3.00s 窗口）

| 线程 | 绑核 | 等效带宽 | G weight/s | cpu4 主频 |
|---:|:---:|---:|---:|---:|
| 1 | 大核 | 2.30 GB/s | 9.22 | 2803200 |
| 2 | 大核 | 4.41 GB/s | 17.62 | 2803200 |
| 4 | 大核 | 8.80 GB/s | 35.18 | 2803200 |
| 6 | 大核 | 9.82 GB/s | 39.27 | 2803200 |
| 8 | 大核 | 10.81 GB/s | 43.25 | 2803200 |
| **12** | 大核 | **12.39 GB/s** | **49.57** | 2803200 |
| 8 | 不绑 | 12.05 GB/s | 48.22 | 2803200 |

4MB 矩阵结果一致（1T 2.26 / 2T 4.39 / 4T 8.77），排除缓存虚高。
SDM845 理论带宽 ≈ 15 GB/s → 12.39 GB/s = **83%**，已接近上限。

## 四、对照 llama.cpp（上一轮同机实测）

| 实现 | 等效带宽 | 2B Q2_0 | 4B PTQ1_0 |
|---|---:|---:|---:|
| llama.cpp `armv8.0` 通用三值后端 | 3.1–3.9 GB/s | 7.05 t/s | 3.22 t/s |
| llama.cpp Q4_K_M（对照，已贴带宽上限） | 9.8 GB/s | — | — |
| **本原型（12 线程）** | **12.39 GB/s** | **21.6 t/s** | **12.5 t/s** |
| **本原型（4 线程，只用大核）** | 8.80 GB/s | 15.3 t/s | 8.8 t/s |

**→ 相对 llama.cpp 的三值后端提速 2.7–3.4 倍，且超过了 Q4_K_M 的 9.8 GB/s。**

## 五、边界（这是 GEMV 微基准，不是完整推理）

**已验证**：三值 GEMV 的 decode 通道、字节级正确性、多线程缩放、主频/绑核行为。

**未包含（真接模型还要做的）**：
1. **每组的 scale**（fp16，每 16/32 组一个）—— 便宜，向量乘一下就完
2. **prefill / 批处理 GEMM** —— 上一轮发现 llama.cpp 的 pp/tg 只有 1.4 倍，
   是最大的破绽；本原型目前只测了 decode（batch=1）
3. attention / KV cache / RMSNorm / RoPE / 采样 / tokenizer
4. 把这套 kernel 接进 llama.cpp（自定义 ggml type + `ggml_vec_dot`），或者做独立引擎

## 六、文件

| 文件 | 内容 |
|---|---|
| `tgemv.c` | 内核 + 测试台（约 200 行） |
| `tgemv` | 4096×4096（4MB）版，10.4 KB |
| `tgemv32` | 4096×32768（32MB）版 |
| `tgemv.s` | 生成的汇编（内循环 26 条指令 / 64 trit） |
| `build-run.ps1` | 编译 + adb push + 多线程跑分 |

**手机端**：`/data/local/tmp/tgemv`、`/data/local/tmp/tgemv32`

---

## 七、第二轮：每组 scale + prefill 批处理 GEMM（`tgemm.c`）

在 GEMV 基础上加了两样：

1. **每组 scale**（float32，每 64 trit 一个）：`Y[r][b] = Σ_g scale[r][g] · Σ_{i∈g} W·X`
2. **批处理**：一行权重解包一次，摊给 **B 个 token**（`float32x4` 累加器 ×2×B）

实测（ROWS=8192, K=4096, 8MB 权重，8MB 校验 OK）：

| B | 线程 | 权重带宽 | 4B 模型换算 |
|---:|---:|---:|---:|
| 1 (decode) | 4 | 6.84 GB/s | 6.87 tok/s |
| 1 (decode) | 8 | 7.66 GB/s | 7.70 tok/s |
| 4 | 8 | 2.97 GB/s | **11.92 tok/s** |
| 8 | 8 | 1.60 GB/s | **12.85 tok/s**（复测 13.81） |

- scale 有代价：decode 从 8.80 → 7.66 GB/s（−13%），换来真实模型可用
- **prefill/decode = 12.85 / 7.70 = 1.67×**（llama.cpp 只有 1.4×），但 B≥4 时已从带宽受限变成**算力受限**
  （权重带宽掉到 1.6–3.0 GB/s，权重读了却算不过来）
- 下一步真正该优化的是 per-token 的 17 条指令（`smull/smlal` ×8 + `vmovl/vcvt/fma` ×6 + 4 loads）

## 八、接口：把手机做成 AI 可调用的工具（`phone_mcp.mjs`）

MCP stdio server（Node，零依赖），已挂进 DSH profile（`mcp-phone`）。

| 工具 | 作用 |
|---|---|
| `mcp__phone__phone_status` | 查看连接 / 主频 / 温度 / 内存 |
| `mcp__phone__phone_bench` | 参数 `B` / `threads` / `pin`，跑三值 GEMM 基准，返回带宽与 tok/s |
| `mcp__phone__phone_deploy` | 把本地最新 `tgemm` 推到手机并 chmod |

验证：`mcp__phone__phone_bench(B=8, threads=8)` → `B=8 1.72 GB/s 4B→13.81 tok/s check=OK`（AI 直接调用手机算力）

注册位置：`C:\Users\zdxwg\.dsh\profiles\web\cordis.patch.yml` 的 `mcp-phone` 段

**注意**：ApkStart 自己的 adb（`adb -L tcp:5044 fork-server server`）会独占手机的 USB 句柄，
导致 `adb devices` 看不到设备 —— 之前就是它。它重启后要再杀一次。

---

## 九、里程碑：没有 Android 的「AI OS」init 跑通（2026-12-21）

`aios_init.c`（静态 2.1MB，NDK `-static`）在真机上跑通，**不依赖 Android / SurfaceFlinger / libdrm**：

```
mount devtmpfs/proc/sys  →  /dev/dri/card0 (DRM master)  →  KMS 1080x2340@60
→ 自绘 5x7 点阵字体  →  /dev/input/event2 (synaptics) 触摸  →  红块跟随手指 + 坐标
```

**用户确认：画面正常、触摸跟随成功。**

流程（每次都要）：
```bash
su -c stop surfaceflinger
su -c stop vendor.hwcomposer-2-3     # 必须一起停，否则 DRM master 拿不到
su -c /data/local/tmp/aios_init &
# 用完：adb reboot  ← 只能用 reboot 恢复（start 服务不行，画面会冻住）
```

### 踩的坑（都已修）

| 坑 | 现象 | 修法 |
|---|---|---|
| **画完不 commit** | SETCRTC ok 但黑屏 | msm DRM legacy：画完要再 `SETCRTC` 一次（每次重绘都 commit） |
| **触摸 event 号会漂** | 重启后 event3 变成 gpio-keys，红块不跟随 | 按名字扫 `/dev/input/event*`（EVIOCGNAME 找 `synaptics`），别写死 |
| **自动亮度把背光压到 69/1023** | 画面在但看着像黑屏 | `settings put system screen_brightness_mode 0` + `screen_brightness 1023`；或停机前先设 |
| 背光节点权限 | `brightness` 属 system:system 644，root 也写不进 | 走 Android settings（`settings put system screen_brightness`） |
| 停 SF 后 `input keyevent` 也挂 | `No service published for: input` | 提前设好亮度，别依赖 Android 服务 |

### 前一轮 KMS 试水（kmstest.c，更小）验证的

- `DRM_IOCTL_MODE_GETRESOURCES` → 2 CRTC / 2 connector
- connector 26 = **DSI**（type 16），mode `1080x2340x60`（clk 155131）
- connector 没绑 encoder（停 HWC 后 encoder_id=0）→ **遍历 CRTC 试 SETCRTC**
- `/dev/graphics/fb0` 是 **Virtual FB（vfb 640x400）**，不是真屏；真屏只能走 DRM

### 下一步（真·AI OS）

1. **模型**：GGUF 加载 / tokenizer / attention+KV / 采样 —— 只有 GEMM kernel 还不够
2. **initramfs + boot.img**：stock kernel（从 `bak_boot_a.img` 取）+ 我们的 ramdisk（init = aios_init + 引擎）
3. 先 `fastboot boot`（不写盘），成了再烧 `boot_a`（备份已在手）

**设备事实**（root 后拿到）：boot_a/b 各 64MB、dtbo 8MB、system 3GB、无 recovery 分区（A/B）；
`CONFIG_KEXEC` 未开；`/sys/firmware/fdt` 可读（已拉 fdt.dtb 546KB）。

---

## 十、里程碑 2：从启动链直启自研 AI OS（2026-12-21，成功）

```
fastboot boot my_boot.img          (原 kernel 13.4MB + 我们的 ramdisk 938KB)
  → 内核跑 /init (PID 1) = aios_init
  → mknod 设备节点（内核没有 devtmpfs！）
  → SET_MASTER / KMS 1080x2340@60  → 真屏画出我们的界面
  → evdev 触摸（按名字扫 synaptics）
```

**用户确认：画面正常、触摸正常。全程没有 Android / SurfaceFlinger / Zygote。**

### 造 boot.img（`build_boot.mjs`）

- 原 `boot_a.img`（64MB 备份）解析：header v1，page 4096，kernel 13,425,059 B @ 4096，
  ramdisk 13,344,512 B @ 13,430,784（gzip cpio，Magisk 改过）。
- 我们的 ramdisk：**newc cpio + gzip**，只放 `/init`（静态 2.2MB）+ `dev/proc/sys/tmp` 目录。
- cmdline **必须删掉** `skip_initramfs` / `root=/dev/dm-0` / `dm=` ——否则内核跳过我们的 ramdisk。
- 设备节点也可以直接写进 cpio（cpio 条目带 rdevmajor/minor，内核 unpack 时 mknod）。

### 踩的坑（这一轮最值钱的）

| 坑 | 现象 | 修法 |
|---|---|---|
| **内核没有 devtmpfs** | `mount("devtmpfs","/dev",...)` 返回 **errno 19 (ENODEV)**，`/dev` 永远空 | 自己 `mknod`：DRM `card0` = 226,0；evdev `event<N>` = 13,64+N；块设备 sda17=8,17 等 |
| **没有诊断通道** | init 在黑盒里跑，看不到任何输出 | **把日志写到 `boot_b` 分区**（`/dev/sde39`，偏移 1MB，备份槽不心疼），失败 25s 后自动 `reboot` 回 Android 再读出来 |
| **PID 1 不能退出** | 第一次尝试 `/init` return 1 → 内核 panic → **Qualcomm CrashDump Mode**（`Attempt to init! exit code=0x00000100`） | 失败分支改成 sleep + reboot，绝不 exit |
| **fastboot 驱动缺失** | `fastboot devices` 空；设备 `VID_18D1&PID_D00D` 状态 `Error`，ProblemCode 28 | 下载 Google USB Driver（dl.google.com，8.3MB）→ UAC 提权 `pnputil /add-driver android_winusb.inf /install` |
| `su -c cp` 参数被拆 | adb shell 里引号被吃，`cp` 收到的参数不对 | 改用 `su -c '...'`（单引号包住整条命令）或写脚本推上去 |
| 诊断文件读不回来 | `dd` 输出被 shell 吃掉、root 文件 0400 拉不下来 | `chmod 644` 后再 `adb pull` |

### 当前系统状态

- 手机现在跑在**我们的 AI OS**里（`fastboot boot`，**没刷盘**）——长按电源 10s 即回 Android。
- 系统里有：KMS 画屏 + 5x7 点阵字体 + evdev 触摸 + 诊断日志（boot_b）+ 失败自动重启。
- **还没有**：LLM 引擎、文字输入、文件系统挂载（`/data` 还没用 mknod 后重试挂过）。

### 下一步（把壳变成大脑）

1. `mknod /dev/sda17`（8,17）→ mount ext4 `/data` → 从 `/data/local/tmp/models/` 读 gguf（Bonsai 2B/4B 已在那）
2. 把 llama.cpp 的 Android 预编译二进制/库 + 模型接进来（或直接调我们的三值 GEMM kernel）
3. 触摸屏软键盘 / 文字输入
4. 固化：`fastboot flash boot_b` 或 `boot_a`（要先有能用的大脑）
