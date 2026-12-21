# 固件目录说明（BYO Firmware）

本仓库**不包含**任何受版权保护的好易通（Besta）官方固件、词典库或字库文件。请自行从个人设备中读取并备份后，按如下目录结构放置：

```text
firmware/
├── ba707_512m/
│   ├── BA707_9XXX.ROM.bin
│   ├── BA707_9XXX.DAT.bin
│   └── tail_0x15400000_end.bin
└── ba709_1024m/
    ├── BA707_9XXX.ROM.bin
    ├── BA707_9XXX.DAT.bin
    └── tail_0x30200000_end.bin
```

- `ba707_512m` 与 `ba709_512m`（512MB 版 CD-700+ / CD-800+）共用 `firmware/ba707_512m/` 下的文件。
- `ba709_1024m`（1024MB 版 CD-800+）使用 `firmware/ba709_1024m/` 下的文件。
- 也可以不放在 `firmware/` 下，而是通过环境变量 `BESTA_FIRMWARE_DIR` 或启动参数 `--firmware-dir <路径>` 指定。
- 模拟器对原始固件文件保持**严格只读**，所有运行时修改都会写入 `state/*_overlay.bin` 副本中。

## 如何从真机导出固件（使用 Project-Muteki besta-tools）

> **安全提示**：全程请**仅使用只读命令**（`list`、`lspart`、`read`）。**切勿**执行 `write` 或 `erase`，以免擦除系统分区或导致设备变砖。

### 步骤 1：安装 `besta-tools`

上游项目：[Project-Muteki/besta-tools](https://github.com/Project-Muteki/besta-tools)（要求 Python >= 3.12）：

```powershell
pip install "besta-tools[prebuilt-libusb]"
```

也可以直接克隆仓库并按其说明从源码安装。

### 步骤 2：进入词典 DFU 模式并配置驱动

1. 将词典通过 USB 连接电脑并进入 DFU 模式（屏幕提示 `besta arm7 usb code update tool ... ready`）。
2. **Windows**：生成 Zadig 预设配置并绑定 WinUSB 驱动（`dfutool` 通过 libusb 直接通信，不使用系统默认的磁盘驱动）：
   ```powershell
   dfutool gen zadig -o ./zadig
   ```
   打开 [Zadig](https://zadig.akeo.ie/)，通过 `Device -> Load Preset Device` 加载 `./zadig/w55pa71.cfg`，为检测到的 DFU 设备绑定 **WinUSB** 驱动。
3. **Linux**：使用 `dfutool gen udev -o ./42-besta.rules` 生成 udev 规则后按说明安装。

### 步骤 3：确认设备与分区偏移

```powershell
dfutool list
dfutool lspart
```

在 `lspart` 输出中确认 `BA707_9XXX.ROM` 和 `BA707_9XXX.DAT` 分区的起始地址与大小。

### 步骤 4：只读导出 3 个 `.bin` 文件

确保目标目录存在后，按对应容量执行只读导出：

**512MB 机型（`ba707_512m` / `ba709_512m`）：**

```powershell
dfutool read -s 0x0        -n 0x400000   -o firmware/ba707_512m/BA707_9XXX.ROM.bin
dfutool read -s 0x400000   -n 0x15000000 -o firmware/ba707_512m/BA707_9XXX.DAT.bin
dfutool read -s 0x15400000               -o firmware/ba707_512m/tail_0x15400000_end.bin
```

**1024MB 机型（`ba709_1024m`）：**

```powershell
dfutool read -s 0x0        -n 0x400000   -o firmware/ba709_1024m/BA707_9XXX.ROM.bin
dfutool read -s 0x400000   -n 0x2FE00000 -o firmware/ba709_1024m/BA707_9XXX.DAT.bin
dfutool read -s 0x30200000               -o firmware/ba709_1024m/tail_0x30200000_end.bin
```

> **提示**：如果 `dfutool lspart` 显示的 `DAT` 分区大小与上述示例不同，请以自己机器 `lspart` 报告的实际起始地址和大小为准，确保 `ROM + DAT + tail` 连续覆盖整颗 NAND。
