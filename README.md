# AI OS — 把大模型当手机操作系统的实验

> 一台 OnePlus 6T（SDM845, 2018）。**没有 Android，没有 SurfaceFlinger，没有 App**。
> 内核起来之后，第一个用户态程序是我们自己的 `init`：它接管屏幕、触摸、USB、文件系统，
> 然后把一个三值量化大模型跑起来——屏幕就是对话，硬件就是工具。

```
kernel → our /init ─┬─ KMS/DRM  → 真屏 1080×2340（不经 SurfaceFlinger）
                    ├─ evdev    → 触摸 + 电源键
                    ├─ configfs → USB gadget + functionfs → adbd（adb shell 可用）
                    ├─ ext4     → /system /apex(loop) /data
                    └─ llama.cpp → 三值 GGUF 模型 → 对话 + 硬件工具调用
```

## 已经跑通的

| 能力 | 状态 |
|---|---|
| 从 bootloader 直接进我们的 OS（`fastboot boot`） | ✅ |
| 接管真屏（KMS 1080×2340）与触摸 | ✅ |
| USB gadget + adbd（root adb shell） | ✅ 需要属性桩，见 `propstub.c` |
| 挂 `/system`、runtime APEX（`linker64` 在里面）、`/data` | ✅ |
| 跑 llama.cpp + 三值模型 | ✅ |
| 开机由模型现场生成问候语并上屏 | ✅ |
| 触摸软键盘 + 发送 + 模型回复 | ✅ |
| 中文显示（HZK16 点阵）+ 拼音输入 + 候选栏 | ✅ |
| 硬件工具：手电筒/振动/背光/电量/温度/CPU/时间/通知灯 | ✅ |
| 自己重启（`/proc/sysrq-trigger` / 电源键长按） | ✅ |

## 实测数据（SDM845，纯 CPU，无 NPU）

模型 qwen35 架构三值量化（GGUF `Q2_0`）：

| 模型 | 大小 | 线程 | prefill (pp) | decode (tg) |
|---|---|---:|---:|---:|
| 2B Q2_0 | 510.87 MiB | 4 | 9.99 t/s | 6.78 t/s |
| 2B Q2_0 | 510.87 MiB | 6 | 11.48 t/s | 7.43 t/s |
| 2B Q2_0 | 510.87 MiB | 8 | 13.23 t/s | 8.31 t/s |
| 4B Q2_0 | 1.12 GiB | 6 | 4.29 t/s | 3.08 t/s |
| 4B Q2_0 | 1.12 GiB | 8 | 4.74 t/s | 3.44 t/s |

- 进程 RSS ≈ 635 MiB（2B），系统空闲占用 ≈ 260 MB / 7.8 GB
- 开机到问候上屏 ≈ 12–13 s（内核 ~9 s + 模型加载 ~0.7 s + 生成 ~2.6 s）

**为什么不用现成引擎的加速？** SDM845 没有 `dotprod` / `i8mm`，只能靠基线 NEON。
仓库里的 `tgemv.c` / `tgemm.c` 是手写的三值 NEON kernel（VTBL LUT + widening multiply-add），
测到 **12.39 GB/s**（12 线程），而 llama.cpp 通用三值后端约 3.8 GB/s —— 这部分还没接回 ggml。

## 踩过的坑（都在 `RESULTS.md` 里）

这个项目 90% 的时间花在下面这些硬件/系统细节上，记在这里省别人几天：

| 现象 | 根因 |
|---|---|
| `/dev` 是空的 | 这个内核**没有 devtmpfs**（errno 19）→ 所有设备节点必须 `mknod` |
| 挂了 `/system` 却找不到 `adbd` | **system-as-root**：真正的文件在 `system/bin/`，要先挂 `/sysimg` 再 bind |
| `execl("/system/bin/adbd")` 返回 ENOENT | Android 10 的 `linker64` 是**指向 APEX 的 symlink** → 必须 loop 挂 `com.android.runtime.release.apex`（ZIP，payload offset **8192**） |
| `UDC` 绑定 `ENODEV` | functionfs 要先被用户态打开（adbd 起起来、写出 ep1）才能绑 UDC → 顺序必须是 **起 adbd → 等 ep1 → 绑 UDC** |
| adbd 起了但走 TCP 5555，不是 USB | OnePlus 定制 adbd 检查 `vendor.oem.sys.usb.config` 必须以 `adb` 开头（没有 init 属性服务）→ `propstub.c` 用 **LD_PRELOAD 拦截 `__system_property_*`** |
| `mount /data` 一直 `EINVAL` | 分区号 >15 时设备号是**动态主设备号 259**，且**每次启动的次设备号都不同**（实测从 259:1 变成 259:58）→ 必须读 `/sys/class/block/sda17/dev` |
| 读 `/data/local` 下文件 `ENOKEY` | OnePlus **PFK 逐文件加密**，密钥只在 Android 起来后才注入 → 趁 Android 在跑，把模型 `cp` 到 `/data/aios` |
| 模型加载报 `no backends are loaded` | ggml 后端按**可执行文件所在目录**找 `libggml-cpu-*.so`；`argv[0]` 只传 `"llama-completion"` 找不到 → 传绝对路径 + `chdir` |
| 屏幕黑但 `SETCRTC ok` | msm DRM 每次重绘后必须**重新 `SETCRTC`**；且自动亮度把背光压到 69/1023 |
| 触摸坐标乱 | **event 号每次重启都会变**（synaptics 从 event3 变 event2）→ 按 `EVIOCGNAME` 扫描名字 |

## 硬件工具（模型可调用）

`aios_init.c` 里的 `tool_exec()`，全部走 sysfs：

| 工具 | 参数 | sysfs |
|---|---|---|
| `torch N` | 0–500 | `/sys/class/leds/led:torch_0/brightness` |
| `vibrate MS` | 毫秒 | `/sys/class/leds/vibrator/{duration,activate}` |
| `bright N` | 0–1023 | `/sys/class/backlight/panel0-backlight/brightness` |
| `battery` | — | `/sys/class/power_supply/battery/{capacity,status}` |
| `temp` | — | `/sys/class/thermal/thermal_zone0/temp` |
| `cpu` | — | `/sys/devices/system/cpu/cpu4/cpufreq/scaling_cur_freq` |
| `time` | — | — |
| `led R G B` | 0–255 | `/sys/class/leds/{red,green,blue}/brightness` |

> 设计取舍：**2B 三值模型靠提示词输出结构化 tool-call 不可靠**。
> 所以硬件动作由 `intent_route()` 做**确定性关键词路由**（中英都认），模型只负责把结果讲成人话。

## 仓库结构

```
aios_init.c             AI OS 全部逻辑（静态链接 C，约 1100 行）
propstub.c              LD_PRELOAD 属性桩，让 OnePlus adbd 认 USB
build_boot.mjs          从原厂 boot.img 生成我们的 boot.img（newc cpio + gzip）
build_cpu_backend.ps1   用 NDK clang 直接编 llama.cpp 的 CPU 后端 .so（不依赖 cmake）
tgemv.c / tgemm.c       手写三值 NEON kernel（12.39 GB/s）
kmstest.c               最小 DRM/KMS 接管真屏测试
parse_boot.mjs          解析 boot.img 头
parse_gguf.mjs          GGUF 元数据/张量解析
phone_mcp.mjs           PC 侧的 MCP 服务（把手机当工具给 agent 用）
zhdata/gen_zh.mjs       生成中文字库数据包 zh.bin（Unicode→GB2312 + 拼音表）
RESULTS.md              完整实测记录与踩坑表
```

## 需要自备的数据（仓库里不含，避免版权问题）

1. **模型**：任意三值 GGUF（`Q2_0`），放到 `/data/aios/*.gguf`
2. **字库**：16×16 点阵字库 `hzk16`（示例用的是宋体点阵，**来源许可见文末**），放 `/data/aios/hzk16s`，
   然后 `node zhdata/gen_zh.mjs` 生成 `/data/aios/zh.bin`（49.7 KB，8178 字 + 413 个拼音音节）
3. **llama.cpp**：Android arm64 预编译包（build 13523）放到 `/data/aios/llama/`

## 怎么跑

```powershell
# 1) 编译 init（静态，NDK clang）
aarch64-linux-android29-clang -O2 -march=armv8.2-a -static -o aios_init aios_init.c

# 2) 打包成 boot.img（读原厂 boot_a.img + 我们的 init + 设备节点 cpio）
node build_boot.mjs device/boot_a.img aios_init device/my_boot.img

# 3) 不改分区直接启动（无损）
adb reboot bootloader
fastboot boot device/my_boot.img
```

启动后：屏幕就是对话界面；`adb shell` 可用（root）。
退出：长按电源键 3–5 秒，或 `echo b > /proc/sysrq-trigger`。

## 路线图

- [x] 无 Android 全栈（init → KMS → 触摸 → USB/adb → /data → 模型）
- [x] 中文显示 + 拼音输入
- [x] 硬件工具（8 个，sysfs）
- [ ] **换内核**：把 `tgemv.c` 的三值 kernel 接进 ggml 的 `ggml_vec_dot_q2_0_q8_0`（当前卡在 Android 10 libc 缺 `memfd_create`）
- [ ] **联网**：USB gadget 加 `rndis` → `usb0` → 走 PC 共享网络（比 WiFi 快得多）
- [ ] **工具配置化**：关键词表从 `tools.conf` 读，加硬件不用重编 init
- [ ] **APK 兼容**：不自己造兼容层，走“AI 层 + AOSP 共存”
- [ ] **NPU**：Hexagon/SNPE，纯 CPU 的天花板就在这里

## 许可与致谢

- 代码：MIT（见 `LICENSE`）
- `llama.cpp`：MIT（ggml-org/llama.cpp，build 13523）
- 中文点阵字库 HZK16：**许可不明（老国标字库）**，本仓库不包含其数据文件；正式发布前建议换成
  文泉驿点阵 / 开源字体栅格化生成的 BMP 字模
- 模型权重（Qwen3.5 架构三值量化）不在本仓库内，遵循其各自许可
