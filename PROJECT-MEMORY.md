# rkgame 1:1 复刻 · 项目长期记忆

> 只增不删。逐轮明细见 `STATUS.md`；逐坑证据链见 `GAP.md`。

## 一、红线

1. 原厂 `icube` / `rkgame` / `driver.so` / 原厂 `cores/` / `autorun` / SD 其余原厂文件 **一律不动**；
   只覆盖**我们自己构建的同名文件**。
2. 改原厂文件前必须**先说「改什么 / 怎么改 / 如何回退」**。
3. **构建产物（`.o`）不入库**；**编译够便宜就不要缓存**。

## 二、算力与执行环境

- **主通道**：CNB 云开发（`cnb.cool`）+ GitHub 构建 CI。云原生**构建** 160 核时/月、
  云原生**开发** 1600 核时/月（独立）。跑完 `cnb workspace workspace-stop --sn <sn>`。
- **替补**：InstaBox 4vCPU/8GiB Debian13（`~/.workbuddy/user-*/INSTABOX.md` + `bin/ibx.sh`）。
  空闲 30 分钟自动暂停；单条 exec ≤600s；免费仅 1 台。**用完 `ibx suspend`**。
- ❌ **禁止用 CI 调试**：调试/验证/读日志一律走云开发 interactive workspace；
  触发 CI 只用于"正式构建产出物"。判据：**若本轮改动不进入"从源码构建 ELF"这条链，就不许用 CI 验证**。

## 三、QEMU 启动链（★ 已有现成方案，不要另造）

**`tools/bootchain.sh`** —— 原厂启动链（U-Boot→kernel→busybox→S80icube→icube→driver.so→rkgame），
已跑通 35+ 轮，启动到 rkgame 约 1 秒。内含 7 条固化结论：

| 编号 | 结论 |
|---|---|
| A | U-Boot 层**跳过**而非绕过（qemu 的 `-kernel/-initrd/-append/-dtb` 是等价实现） |
| B | **不要 `-nodefaults`**：ARM virt 的 pl011 依赖 `-serial` 实例化 |
| C | `efi-virtio.rom` 缺失 ⇒ 用 `-net none` 绕开 |
| D | cpio 必须用**系统 cpio**（name padding 相对整个流对齐，手写差 2 字节 ⇒ VFS panic） |
| E | ★★ **原厂 zImage 在 QEMU 必挂**（RK3036 专用，无 dummy-virt/pl011/arch_timer）。用 Alpine armv7 netboot **`vmlinuz-lts`**（不是 `vmlinuz-virt`，后者 404） |
| F | 真实设备：`-global virtio-mmio.force-legacy=false -device virtio-gpu-device`；ALSA 用 `snd-dummy`；kmods 来自 `tools/fetch_kmods.sh`；注入 `/etc/init.d/S00cgmmod` |
| G | CNB 云开发闲置 3–5 分钟即回收 ⇒ 脚本设计为**一次 ssh 跑完** |

**QEMU 命令行（已验证）**：
```sh
qemu-system-arm -M virt -cpu cortex-a7 -m 2048 \
  -display none -serial stdio -monitor none -no-reboot -net none \
  -global virtio-mmio.force-legacy=false -device virtio-gpu-device \
  -kernel $V/vmlinuz -initrd $V/initramfs.cpio.gz \
  -append "console=ttyAMA0 rdinit=/sbin/init loglevel=7"
```

**evdev/uinput 端到端测试**：`tools/pnp_qemu.sh`（复用上面链路 + 注入 `pnp_test`）。

## 四、真机事实（实测）

| 项 | 值 | 来源 |
|---|---|---|
| glibc | **2.29**（`/lib/libc-2.29.so`） | 42 轮 `env.txt` |
| 权限 | `uid=0 gid=0`（root） | 同上 |
| SD 挂载点 | `/mnt/sdcard`，`/sdcard` 是其符号链接 | `env.txt` maps |
| 产品路径 | `/mnt/sdcard/cubegm/rkgame` | 同上 |
| controller_db | `/sdcard/cubegm/controller_db.txt`（426 条含注释，381 条可用） | trace.log |
| 内核 | 4.4.143，`CONFIG_INPUT_UINPUT=y`、`CONFIG_INPUT_EVDEV=y` | `device_running.config` |
| 已有设备 | `/dev/input/event0` = AT 键盘 | 实测 |
| 原厂测试入口 | `main()` 支持 `<autorun file="/USBJoystickTest">` 与 `/JoystickTest` | `FUN_00009b58_main.c` |

## 五、evdev 子系统（R517/R518/R519-R534 定案）

### 产品代码关键语义

- `build_btn_order()` 必须按 **RetroArch 官方四段顺序** 枚举：
  ① `KEY_UP..KEY_DOWN` ② `BTN_MISC..KEY_MAX` ③ `0..KEY_UP-1` ④ `KEY_DOWN+1..BTN_MISC-1`
  上限 32（对齐 `UDEV_NUM_BUTTONS`）。
- `match_prof()` 优先级：①(vid,pid)+名字双命中 ②(vid,pid) 唯一候选 ③名字单向子串 ④NULL。
- `is_gamepad()`：`BTN_SOUTH`/`BTN_GAMEPAD` 任一，或 `ABS_X`+`BTN_TRIGGER`。
- **R324 失败退避 1s**：`cgm_evdev_open()` 在枚举失败后 `g_backoff_until = now + 1`。
  ⇒ **任何自动化测试的插入间隔必须 > 1s**，否则产品根本没机会打开设备（曾因此误判 30 台全败）。
- **R518 归属唯一**：`g_owner_rdev[]` 保证一条物理设备只归最低号 slot。

### 观测接口（纯观测，不参与逻辑）

```c
unsigned int cgm_evdev_state(int slot);     // 当前 rkgame 位域
const char   *cgm_evdev_devnode(int slot);  // 实际打开的 /dev/input/eventN
int           cgm_evdev_btn_count(int slot);// 枚举出的按键个数
```

### ★ uinput 造设备的两个必踩坑（实测）

1. **必须先 `UI_SET_EVBIT(EV_KEY)` / `UI_SET_EVBIT(EV_ABS)`**，否则 `UI_SET_KEYBIT`/`UI_SET_ABSBIT`
   全部无效，`EVIOCGBIT` 返回长度正确但**全零位图**。
2. **必须 `UI_ABS_SETUP` 设定量程**（X/Y `[-32768,32767]` flat=1024；hat `[-1,1]`），
   否则 absinfo 全 0，产品 `ai.maximum > ai.minimum` 不成立 ⇒ 该轴永久标记未校准 ⇒ 轴分支被跳过。
3. 定位自己造的 eventN：`UI_GET_SYSNAME` + `/sys/class/input/<sysname>/event*/`，
   并用 `EVIOCGNAME`+`EVIOCGID` 双校验（**必须先挂 sysfs**）。

## 六、门禁纪律（血的教训）

- ★★★ **门禁必须双向自证**：正向绿 **且** 反向（故意注入缺陷）必须红。
  本轮两次踩"假绿"：
  1. 测试用产品 `g_btn_code[]` 取 keycode 再注入 = **拿答案问答案**；
  2. 虚拟设备只在段② 有键 ⇒ "四段式"与"仅段②"结果相同，无法区分。
  **最终做法**：期望值由测试按**外部规格**（libretro 官方四段）在**自建位图**上独立推算；
  并保证测试设备在段①③④ **也有键**（真机国产手柄上报 `KEY_*` 的情形）。
- ★★ **验证前先确认读到的是本次产物**：曾把上一轮的 `pnp_boot.log` 当成本次结果，误判一整轮。
- ★★ **不要掩盖错误**：`2>/dev/null`、`|| echo 0` 之类会制造"看起来没失败"的假象。
- ★ **原子写文件**：禁止 `open(path,'w')` 直接覆盖唯一副本（曾把 `tools/sync_mirror.py` 变 0 字节）。
  一律 `<path>.tmp` → 校验 → `os.replace`。
- ★ **同一规则禁止写两处**：消费者只许转发或读取，不许重述。

## 七、当前状态快照（2026-12-14）

| 项 | 状态 |
|---|---|
| 编译期双轨（宽松/严格） | 213/213 = 100%，假绿 0 |
| evdev 即插即用门禁 | **建立完成**：正向 294 绿 / 反向 92 红 |
| QEMU 启动链 | 可复跑（`tools/bootchain.sh` / `tools/pnp_qemu.sh`）|
| 待办 | ① 把 pnp 门禁接入 CI（仅正式构建时）② 真机复验 R518 拔插 ③ SRAM 链回归 |
