> 作品集：[tidegale.github.io](https://tidegale.github.io/) （两个项目的实现、实测数据和没做完的部分都在这一页）

> 开发日志：[Docs/开发日志.md](Docs/开发日志.md) （按天记的推进和卡点）

> 2.0 硬件自制底板实录：[Docs/硬件改版_2.0实录.md](Docs/硬件改版_2.0实录.md) （从 1.0 资源瓶颈到 F407 原理图、分阶段焊板、电源 Bring-up 与排障复盘）


# 智能门锁 · OTA 版（2.0 自制 STM32F407VET6 集成底板正式封版）

> 从零重建的智能门锁项目，核心是 A/B 双分区 OTA（空中升级）与自制高可靠性硬件底板，把「能升级」和「升级失败不变砖」做扎实。
> 当前主线（2.0）：自制 `STM32F407VET6` 集成底板（512KB Flash / 128KB RAM / 168MHz），正式封版标签 `v2.0-f407-final`。
> 历史 1.0 基线：STM32F103RCT6 开发板版本（256KB Flash / 48KB RAM）完整代码已封存归档在标签 `v1.0-f103-final`。

![智能门锁 2.0 封版全功能硬件实拍](Docs/images/hw_05_v2_final_full.jpg)

![OLED B 槽全功能运行状态实拍](Docs/images/hw_06_v2_oled_slotb.jpg)

---


## 目录结构

```
智能门锁_OTA/
├── README.md                  本文件
├── Bootloader/                独立工程，烧在 0x08000000（32KB，BOOT_ADOPT_ENABLE=0 已封版）
│   └── Core/Src/main.c        上电读扇区 2 元数据 → 整槽 CRC32 校验 → 试启动计数/回滚 → 跳转
├── App/                       主程序工程，A 槽 0x0800C000 / B 槽 0x08040000
│   ├── Core/Src/
│   │   ├── main.c             VTOR 兜底、外设初始化、OTA 试启动确认（trial=0）
│   │   ├── freertos.c         FreeRTOS 任务拉起与串口命令行（F/N/X/E/S/W/B/L/M/D/A/R）
│   │   ├── ota_service.c      串口环形缓冲收升级包 → 写入 W25Q128 → 校验写入目标槽
│   │   ├── ota_meta.c         扇区 2 元数据读写（magic + CRC32 自校验）
│   │   ├── crc32.c            软件流式与整块 CRC32 校验
│   │   ├── w25q.c             板载 W25Q128 SPI2 驱动（JEDEC 0xEF4018）
│   │   ├── lock.c             PE0 互斥开锁（3s 自动关闭 / 5s 硬上限）+ PC6 门磁 + 蜂鸣器
│   │   ├── app_key.c          4×4 矩阵键盘 15ms 消抖扫描与按键队列
│   │   ├── app_pass.c         4 位密码验证与连错 3 次锁定 30s 状态机
│   │   ├── app_oled.c / ssd1306.c  I2C1 OLED 5 行局部刷新与总线自愈
│   │   ├── app_fp.c / as608.c      AS608 UART4（57600）驱动与 PC8 触摸触发识别
│   │   └── esp8266.c          ESP-01S USART3（115200）纯 C MQTT 3.1.1 客户端与多 Broker 容灾
│   ├── Core/Inc/              对应模块头文件
│   └── MDK-ARM/
│       ├── App.uvprojx        A 槽工程（IROM1 = 0x0800C000，大小 0x34000）
│       └── AppB.uvprojx       B 槽工程（IROM1 = 0x08040000，大小 0x40000）
├── Tools/
│   ├── send_fw.py             串口发升级包脚本
│   ├── mqtt_check.py          PC 侧 MQTT 远程开锁验证脚本
│   └── make_bad_pkg.py        造坏包脚本（用于回滚实验）
└── Docs/
    ├── images/                2.0 原理图导出与分阶段焊板实拍图
    ├── 分区表.md              Flash 分区详细说明
    ├── 调试记录.md            每一步踩过的坑和排查过程
    ├── 开发日志.md            按天记录的推进节点
    ├── 测试记录_回滚实验.md   三次回滚实测记录
    ├── 硬件改版_设计说明.md   2.0 硬件改版设计记录
    └── 硬件改版_2.0实录.md    2.0 自制 F407 底板图文工程实录
```

---

## Flash 分区（STM32F407VET6 512KB = 0x80000）

F407 内部 Flash 为非对称扇区，按扇区边界规划如下（固件体积统一按较小的 A 槽 208KB 上限控制）：

| 区间 | 地址范围 | 大小 | 占用扇区 | 用途 |
|---|---|---|---|---|
| Bootloader | `0x08000000` - `0x08007FFF` | 32KB | 扇区 0、1 | 上电校验元数据、试启动计数、回滚与跳转 |
| 元数据 | `0x08008000` - `0x0800BFFF` | 16KB | 扇区 2 | 独立扇区存放活动槽、试启动标记与结构自校验 CRC32 |
| App-A | `0x0800C000` - `0x0803FFFF` | 208KB | 扇区 3 + 4 + 5 | 主程序槽 A（同时作为升级包体积硬上限） |
| App-B | `0x08040000` - `0x0807FFFF` | 256KB | 扇区 6、7 | 主程序槽 B（含 48KB 冗余余量） |

板载外部 W25Q128（16MB SPI2 Flash）：

| 区间 | 地址范围 | 用途 |
|---|---|---|
| `0x000000` - `0x03FFFF` | 256KB | 升级包整包校验暂存区（对应 208KB 上限） |
| `0x040000` - ... | 剩余空间 | 扩展预留 |

---

## 模块清单

### 阶段一：基础（先跑通再说）
- [x] CubeMX 建工程，点灯
- [x] 串口 printf 重定向
- [x] 系统时钟、滴答定时器

### 阶段二：外设
- [x] OLED（SSD1306，硬件 I2C）
- [x] 4×4 矩阵键盘（行扫描 + 消抖状态机）
- [x] AS608 指纹（UART + 协议帧解析）
- [x] ESP8266（手写 MQTT 3.1.1 远程开锁）
- [x] W25Q128（SPI2 读写 + 256KB OTA 暂存区）
- [ ] W25Q128 开锁日志与掉电保存（后续扩展，未纳入 2.0）

### 阶段三：RTOS
- [x] FreeRTOS（实时操作系统）移植
- [x] 任务划分：OLED / KEY / LOCK / FP / PASS / ESP / CMD(OTA) 加默认心跳共 8 个任务
- [x] 队列、互斥量同步
- [x] 三次失败锁定状态机

### 阶段四：OTA（核心）
- [x] Bootloader（引导加载程序）：元数据读写 + CRC 校验 + 跳转
- [x] App：升级模块（读暂存区 → 写另一分区 → 校验 → 切标记）
- [x] 试启动 + 三次失败回滚（坏包实验实测）
- [x] 升级包传输：串口收包 → W25Q 暂存
- [ ] ESP8266 无线拉取升级包（后续扩展，未纳入 2.0）

---

## 怎么升级（2.0 F407 双镜像流程）

两个 Keil 工程共用同一份源码，仅目标名、输出目录与链接地址不同：

| 工程 | IROM1 | 产物 | 烧到 |
|---|---|---|---|
| `App/MDK-ARM/App.uvprojx` | `0x0800C000` / `0x34000` | `AppA.bin` | A 槽 |
| `App/MDK-ARM/AppB.uvprojx` | `0x08040000` / `0x40000` | `AppB.bin` | B 槽 |

```bash
# 编译 + 导出 bin（fromelf 在 Keil 的 ARMCC 目录下）
UV4.exe -b App/MDK-ARM/App.uvprojx  -j0 -o build_AppA.log
UV4.exe -b App/MDK-ARM/AppB.uvprojx -j0 -o build_AppB.log
fromelf.exe --bin -o 门锁OTA升级包/AppA.bin App/MDK-ARM/APP/APP.axf
fromelf.exe --bin -o 门锁OTA升级包/AppB.bin App/MDK-ARM/APPB/APPB.axf

# 发升级包（apply = 发完自动升级并复位）
python Tools/send_fw.py COM4 门锁OTA升级包/AppB.bin apply
```

板子侧串口命令（`115200`）：`F` 查指纹、`N` 录指纹、`X` 清指纹库、`E` 查联网/Broker 状态、`S` 查门磁/触摸/跳线、`W` 复测 W25Q128、`B` 蜂鸣器、`L` 模拟开锁、`M` 读元数据、`D` 进收包模式、`A` 校验搬运并复位、`R` 软复位。

---

## 当前进度（2.0 全流程已完成封版）

| 阶段 | 状态 |
|---|---|
| 1.0 基线归档（F103） | ✅ 已封存为标签 `v1.0-f103-final` |
| 2.0 硬件改版与电源 Bring-up | ✅ F407 底板、四路供电（+12V/+5V/+3.3V-EXT/+3.3V-WIFI）与板级排障实录 |
| 2.0 Bootloader 与 A/B OTA | ✅ 32KB Bootloader + 扇区 2 元数据 + W25Q128 暂存 + A/B 切换 + 3 次坏包回滚 |
| 2.0 外设与 FreeRTOS 全业务 | ✅ OLED 5 行 / 4×4 键盘队列 / 密码 3 次锁定 / PE0 板载继电器与门磁 / AS608 触摸指纹 / ESP-01S MQTT |
| 2.0 量产封版与双镜像验收 | ✅ 全功能 `AppB.bin` A→B 零丢包升级转正，`BOOT_ADOPT_ENABLE = 0` 严格校验封版（`v2.0-f407-final`） |

---

## 2.0 的验收标准

| # | 验收项 | 怎么验 | 状态 |
|---|---|---|---|
| 1 | 双分区 OTA 切换 | A 槽发全功能 `AppB.bin`（35948B）切到 B，`dropped=0`、CRC 一致且复位后 `vtor=0x08040000`、`ota trial confirmed` | ✅ `test-v2-ota` / `v2.0-f407-final` |
| 2 | 试启动失败回滚 | 坏包连续三次启动失败后 `rollback 1 -> 0` 退回旧槽，封版 `BOOT_ADOPT_ENABLE=0` 严格校验官方 CRC | ✅ `test-v2-ota` / `v2.0-f407-final` |
| 3 | 本地与远程全业务 | 4×4 密码 `1234+`（错 3 次锁 30s）、AS608 `PC8` 触摸识别、ESP-01S 多 Broker 容灾 MQTT `lock/cmd: open` 驱动板载 `RLY1` 吸合 12V 锁 | ✅ `test-v2-rtos-local` / `test-v2-fp` / `test-v2-mqtt` |

---

## 步骤与验证标签

功能开发均在实板跑通后提交并打标签。下面是 2.0（F407）主线标签与 1.0（F103）历史标签：

### 2.0 主线标签（STM32F407VET6 自制底板）

| 标签 | 验什么 | 结论 |
|---|---|---|
| `test-v2-blink` | F407VET6 最小系统（168MHz + PA15 心跳 + 串口） | 调度时钟与最小系统正常起振 |
| `test-v2-onboard` | 板载 W25Q128（`0xEF4018` / `bad=0`）、蜂鸣器、锁控与强制 OTA 脚 | 全部板载外设读写正常 |
| `test-v2-ota` | F407 32KB Bootloader、扇区 2 元数据、W25Q 暂存、A→B→A 切换与 3 次坏包回滚 | `COM4` 0 丢包、A/B 切换与 `rollback 1 -> 0` 全通 |
| `test-v2-periph` | `PE0` 锁控与全外接外设（I2C1 OLED、4×4 键盘、PC6 门磁、AS608、ESP-01S） | 硬件握手与全键位 100% 通过 |
| `test-v2-rtos-local` / `fix-v2-rtos-basepri` | FreeRTOS CMSIS_V1 + TIM6 底座 + OLED/键盘/密码/锁体门磁，修复调度前 `BASEPRI=5` 屏蔽 TIM6 白屏 | 密码 `1234+` 开锁、3 次锁定与 5 行局刷全通 |
| `test-v2-fp` | AS608 指纹驱动与 `PC8` 触摸触发识别任务，恢复 `App.uvprojx` A 槽 `0x0800C000` | `N` 录入、`score=174/154` 开锁续期、`no match` 与 `X` 清库全通 |
| `test-v2-mqtt` | 装回板载 `RLY1` + 加高排母，ESP-01S（`AT+CWMODE=1` 后 `AT+RST`）+ 手写 MQTT 3.1.1 + 多 Broker 容灾 | 自动容灾连上 `test.mosquitto.org`，`open` 吸合板载锁并回传状态 |
| `v2.0-f407-final` | 全功能 `AppB.bin`（35948B）A→B 零丢包转正，`BOOT_ADOPT_ENABLE=0` 封版 Bootloader 校验 `0x50338582` 跳 B 槽 | 软硬件全功能封版，加高排母与板载继电器实拍收口 |

### 1.0 历史标签（STM32F103RCT6，归档于 `v1.0-f103-final`）

| 标签 | 验什么 | 结论 |
|---|---|---|
| `test-clock-tick` | `HAL_GetTick()` 是否真按毫秒走 | 1 秒计到 1000 附近，时钟基准正确 |
| `test-freertos-blink` | FreeRTOS 起来后两个任务能否独立点灯 | 两灯不同频闪烁，调度正常 |
| `test-oled` | SSD1306 5 行显示 + I2C 出错恢复 | 长时间运行不冻结，`i2c err` 不再增长 |
| `test-keypad` | 4×4 键盘 16 个键位 | 逐个按下，`[KEY] 字符 r= c=` 行列号全对 |
| `test-lock` | 继电器锁体状态机 | 请求后开 3 秒自动回锁，电平与日志一致 |
| `test-fp-search` | AS608 57600 波特率 1:N 搜索 | 匹配成功开锁，`score<100` 拒绝 |
| `test-pass-lock` | 密码 `1234` + 连错 3 次锁 5 分钟 | 倒计时实测 298s，锁定期正确密码也拒绝 |
| `test-mqtt` | ESP8266 连热点 + 手写 MQTT 3.1.1 | 手机发 `open` 开锁，`lock/state` 回执可见 |
| `test-crc-vector` | 用标准向量 `123456789` 算 CRC32 | 输出 `0xCBF43926`，与 CRC-32/ISO-HDLC 标准值一致 |
| `test-meta-magic` | 把 magic 改成 `0x12345678` 再写回 Flash | 上电打印 `meta invalid`，第一道检查生效 |
| `test-meta-crc` | magic 正确但改 `boot_count` 不重算 CRC | 上电打印 `meta invalid`，第二道检查生效 |
| `test-flash-selftest` | 擦写 8KB 到 B 分区并逐字比对 | 2048 个字 0 错误，A 分区 CRC 前后一致 |
| `test-w25q-id` | 通过 SPI2 读 W25Q128 的 JEDEC ID | 返回 `0xEF4018`，链路正常 |
| `test-w25q-rw` | 擦一个 4KB 扇区、写 256 字节、读回比对 | `bad 0`，擦写读链路正常 |
| `test-ota-dual` | B 槽装按 B 地址链接的镜像 | `[App] main=0x0801F84D VTOR=0x0801C000`，确实从 B 区执行 |
| `test-ota-loop` | 串口发 30400 字节升级包，A→B→A 走两遍 | 两次 `dropped=0`、CRC 与本地文件一致、回程不卡死 |
| `test-rollback` | 坏包（复位向量指到 0xFF 区）连续三次启动失败 | `boot_count` 1→2→3 后打出 `rollback 1 -> 0`，旧槽正常跑起来 |
| `test-ota-prepare` | 把 A 区固件复制到 W25Q128 暂存区 | `bad 0`，升级包准备就绪 |
| `test-ota-corrupt` | 故意改坏升级包的 CRC | Bootloader 拒绝启动坏槽并切回 |

```bash
git tag                      # 看全部标签
git checkout test-mqtt       # 切到某一步的验证状态
```

---

## 构建环境

版本从工程文件里读的，不是凭记忆写的（`App.uvprojx`、`App.ioc`、`App/FreeRTOS/Source/include/FreeRTOS.h`）。

| 项 | 内容 |
|---|---|
| MCU | STM32F407VET6，Cortex-M4F，512KB Flash / 128KB RAM，168MHz |
| IDE | Keil MDK，编译器 ARMCC V5.06 update 6 (build 750)，未启用 ARMCLANG（AC6） |
| 器件支持包 | `Keil.STM32F4xx_DFP` 1.0.8 |
| 固件包 | STM32Cube FW_F4 V1.28.3（HAL 驱动来自这里） |
| RTOS | FreeRTOS Kernel V10.3.1，CMSIS_V1，端口 `portable/RVDS/ARM_CM4F`，`TIM6` HAL 时基，`heap_4`（32KB 堆），8 个任务 |
| 外部存储 | 板载 W25Q128（SPI2 PB13/14/15 + PB12 CS），JEDEC ID `0xEF4018` |
| 烧录 | J-Link（SWD，Erase Sectors + Reset and Run）。Bootloader 烧 `0x08000000`，App 烧 `0x0800C000` |

两个 App 工程（`App.uvprojx` / `AppB.uvprojx`）的源码和编译配置一致，仅目标名、输出目录与 IROM1 链接地址不同。

烧录顺序：先烧 App，再烧 Bootloader（必须勾选 `Erase Sectors` 而不是全片擦除，避免擦掉另一槽和扇区 2 元数据）。

封版说明：当前 `Bootloader/Core/Src/main.c` 中 `BOOT_ADOPT_ENABLE = 0`（已正式封版），上电严格校验扇区 2 元数据中的官方 CRC32，未登记校验的调试镜像不会再被自动认领。

## 设计说明

分区表、升级流程和每一步的取舍见 [Docs/分区表.md](Docs/分区表.md)。

每一步实际遇到的问题、拿到的证据和最终改法见 [Docs/调试记录.md](Docs/调试记录.md)。

2.0 自制 F407 底板从原理图设计、分阶段焊板到排障复盘见 [Docs/硬件改版_2.0实录.md](Docs/硬件改版_2.0实录.md)。
