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


## 八、R587（2026-12-26，62号日志机制级修复，已交付待 63 号真机验收）

### 62号根因（trace 116MB 全量 + 原厂机器码 + kernel joydev 源码）
- **1拖2 肩键对调**：slot0（0810:0001）12 键 0x120..0x12b，profile 366 写 l=6 r=7 l2=4 r2=5
  ⇒ 0x124/0x125 出 L2/R2、0x126/0x127 出 L1/R1；原厂 `joystick.zip` 的 `0810_0001_0110`
  = `Y,B,A,X,TL1,TR1,TL2,TR2,SELECT,START,0,0,0,0,0,0,0,1,4,5` ⇒ 序号4/5=L1/R1、6/7=L2/R2，
  方向组 USB_Table[16..19]=0,1,4,5 覆盖 ABS_X/Y 与 HAT0X/Y。原厂表才对。
- **slot1 伪 R2**：R586 位置兜底补空在 pr!=NULL 也跑，把 BTN_MODE(0x13c)→L2(0x100)、
  BTN_THUMBL(0x13d)→R2(0x200) 填进 profile 237 留给轴扳机(l2_ax=+2 r2_ax=+5)的空槽
  （trace ts=46647 铁证）。
- **卡顿/音效延迟**：zip 每次 Find 从第 0 项线性 fseek+十余次 fread（62号 75.9万 fseek、
  37.8万 fread、37.9万 ZIPNAME；Open→Close 121 次中位 461ms 最大 2190ms；_001.raw
  200,656 次比较 0 命中）；缩略图线程每 ~1.07s 重扫；主菜单
  `while (DisplayThumbnailflag & 8) usleep(1000)` 忙等（最长连续 5310 次，硬下界 ≥5.31s，
  期间不读手柄不调 SoundPlay）；空闲 slot2/3 因 !any_free 写反 + topology_changed 无 watch
  恒真每 ~0.5s 全扫 /sys/class/input（111 次 RESCAN slot2）；且 62号实际把 rkgame.diag
  当 rkgame 跑（diag 自身无锁日志/128 次缓存时间戳/每 1s fdatasync 放大卡顿）。
- **QEMU ambig 抓到的历史崩溃**：AudioProcess `ldrh [r2,#2]` r2=0，SoundPlay MP3 分支
  先写 SoundPlayer[slot] 非空再写 +0x18/+0x1c=0，Mp3DecodeLoop 提前 return 不填 +0x18。

### R587 修复（提交 648f3fce → 84df3880 → 48ea7f9 → 71ba874，本地未 push）
- `evdev_gamepad.c`：原厂 joystick.zip 标定优先（`<vid>_<pid>_<ver>`→`<vid>_<pid>`，
  buttontoi 值；按键按 kernel joydev.c keymap 序号；轴按 absmap + joydev_correct +
  原厂 0xc400 四组方向阈值 -0x58ef/+0x58f0）；位置兜底仅 pr==NULL && !use_fcfg；
  热插拔仅 inotify + 开机≤3 次有界补扫；版本探针 0x1e01 b=0x587；
  `CGM_DISABLE_FCFG=1` / `CGM_JOYSTICK_ZIP` 测试钩子。
- `readusbjoy_evdev.c`：0x40/0x48 方向掩码修为原厂 ~0xa0、0x80/0x20。
- `unzip.cpp`：unz_s 中央目录内存索引（pos_cd 基址必须 = offset_central_dir；unzClose 释放；
  32 位 TUnzip 仍 0x240；Find/Get/Unzip O(1) 定位 0 步进；ZIPNAME 逐候选探针移除）。
- `mui_DisplayThumbnail.c`：16 桶 seq_mask 负缓存 + 像素缓存；修 R326 残留 seq=1 盖
  menu.raw；源左/上=0（机器码 0x150c8/0x150cc）；'T' 探针。
- `cgm_diag.c`：日志有界 try-lock 整行追加；now_ms 每次 CLOCK_MONOTONIC；1s write +
  15s fdatasync（崩溃仍 sync）；新增 'P' 轮询停滞探针。
- `AudioProcess.c`：槽位 +0x18/+0x1c 任一为 NULL 则跳过混音。
- 门禁：evdev3_test 连续 BTN_MISC+k 注册、按 btn_code[pos] 注入、EV3_MODE=joyzip；
  evdev3_assert 新增 --no-probe（formal ambig/nonpad 无 tag=K 时跳过位域仅断言行为）。

### R587 交付指纹（已换装 `_sdcard_drop/latest_sram/cubegm/`，旧版备份 `build/r586_backup/`）
- `rkgame` 5,486,136 B sha256=4be3d21593626db41bff6bd71ce2217e2dc4b552df206f0a95652ff5fbbf6223
- `rkgame.diag` 5,553,988 B sha256=ec258d87e8ae954621014d05d90c43bb5c2f1e0557f798440801e4e6b88e2100
- 构建收据：CGM_UPGRADE=both，git_sha=48ea7f9，built=2026-12-26T11:20:33Z；交付说明 `_sdcard_drop/DELIVERY-R587.txt`。
- 验证：test_evdev_60 71/71 ×2 ABI；test_unzip_cache 17/17 ×2；test_thumbnail_cache 7/7 ×2；
  test_audio_guard 2/2 ×2；5/5 变异转红；62号事件 A/B 回放修正三处；
  QEMU diag 4 趟全 PASS rc=0；QEMU formal 4 趟全 PASS rc=0。
- ★ 62号教训：用户把 diag 当 rkgame 跑，验收卡顿/音效必须用正式版 rkgame；
  diag 仅按需临时使用。待 63 号真机日志。


## 九、R588（2026-12-27，QEMU 门禁扩轮 + 重叠序号 profile 修正，已交付）

### 背景
用户手头只有两种手柄，无法广泛实测 ⇒ 按方案第 1 条把 QEMU 门禁随机手柄抽取
从 1 轮扩到 CGM_GATE_MAIN_ROUNDS 轮（每轮不同种子独立全位域断言）。

### 改动（提交 a13d40b / 3b48dc7 / 641176b，本地未 push）
- `tools/upgrade_gate_qemu.sh`：主趟 N 轮随机抽取（种子 20260000+r*7919）；
  write_init 第 5 参 EV3_SEED，全部改 ${n:-}（set -u 下 4 参调用会把 S00cgmmod
  截断 0 字节 ⇒ EV3 不启动，装置缺陷已修）。
- `src/upgrade/evdev_gamepad.c`：`map_at` 覆盖写 → **按位合并 |=**。扩轮后 QEMU
  diag nonpad 抽到官方 profile `046d c20b`（b=0 且 l2=0，两槽同指序号 0），
  覆盖写使 l2 覆盖 b 的 RK 位；官方 autoconfig 语义下重叠序号应并集，与
  setup_fcfg_map 的 |= 口径一致。新增 C13 回归 + 变异 M5 自证（覆盖写必红）。

### 交付指纹（已换装 `_sdcard_drop/latest_sram/cubegm/`，旧版备份 `build/r587_backup/`）
- `rkgame` 5,486,136 B sha256=4ff4c992054ae0c31b7058bf5ddb9ed6d090d790105a4fbe148eefb13177f5de
- `rkgame.diag` 5,554,024 B sha256=4f961ac8929bd318640fd54bd31175403214618ad601d80da1e71cde1d7d480a
- 交付说明 `_sdcard_drop/DELIVERY-R588.txt`。
- 验证：test_evdev_60 74/74 ×2 ABI；QEMU diag 8 趟全 PASS rc=0；QEMU formal 8 趟全 PASS rc=0。
- 门禁装置教训：扩轮/重跑时勿并发 hammer exec（会造成装置时序假红）；单趟秒数
  不足时用 CGM_GATE_SECS_EVDEV 提时。首次扩轮 diag r3 的 flaky SIGSEGV（wcstof
  NULL，串口拼接污染）未复现，判为 diag 插桩时序下既有潜伏路径，待复现再收敛。
