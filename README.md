# besta-emu

好易通（Besta）**CD-700+（BA707）/ CD-800+（BA709）** 全系统真机模拟器（C++20 / Win32 / Unicorn 2.x）。

基于对 W55PA71（ARM7TDMI）SoC 的逆向与实机校准，支持完整启动原厂系统、触摸屏与触控边框、实体键盘复刻、电脑键盘直输、虚拟 SD 卡、声音输出、即时存档与速度校准。

> **免责声明**：本项目仅用于个人设备学习、研究与数据备份。仓库**不包含**任何官方固件、词典库或字库文件，用户需自行从本人拥有的设备导出固件使用。

## 主要特性

- **多机型配置**：支持 `ba707_512m`（CD-700+ V0.37）、`ba709_512m`（CD-800+ V0.37）、`ba709_1024m`（CD-800+ V0.02）。
- **外设模拟**：
  - ILI9320 LCD 显示与 1x/2x/3x 缩放、PNG 截图
  - NAND Flash 只读加载 + 写时复制（`state/*_overlay.bin`）持久化用户盘
  - FAT16 虚拟 SD 卡（`A:` 盘只读挂载）
  - WaveOut 音频输出
  - W55PA71 Timer0、GPIO、触摸 ADC（支持手写输入法）与自动关机处理
- **交互体验**：
  - 复刻实机键盘与屏幕两侧触控菜单
  - 支持电脑键盘直输与 `Ctrl+V` 粘贴
  - 快速进桌面、即时存档 / 读档（`.bst`）
- **速度模式**：
  - `0.5x` / `1x` / `2x` / `4x`：基于墙钟时间调度（`1x` 锁定 Timer0 = 963.765 Hz 与经实机校准的总线等待周期）
  - `Max`：不节流全速运行（性能取决于主机单核）

## 构建环境要求

- Windows 10/11 x64
- Visual Studio 2022（MSVC，支持 C++20）
- CMake >= 3.20
- [Unicorn Engine](https://www.unicorn-engine.org/) 2.x（包含 `include/unicorn/*.h` 与 `lib/unicorn.dll`）

## 编译步骤

方式一：将 Unicorn 2.x 放到 `third_party/unicorn/` 后直接构建。

方式二：通过 `-DUNICORN_ROOT` 指定路径：

```powershell
cmake -S . -B build -DUNICORN_ROOT=C:/path/to/unicorn
cmake --build build --config Release
```

构建完成后会在 `build/Release/` 生成：

- `besta_emu.exe`：GUI 模拟器主程序
- `besta_emu_test.exe`：单元与集成测试
- `besta_bench.exe`：基准测试运行器

## 放置固件（BYO Firmware）

详见 [firmware/README.md](firmware/README.md)。支持**任意文件夹、任意文件名**，自动识别：

- **单文件整片镜像**（如 `dfutool read -s 0 -o full.bin`，`>= 256 MB`）
- **三段式镜像**（`ROM` + `DAT` + `tail`）

指定目录的方式（按优先级）：

- 启动参数：`--firmware-dir C:\path\to\firmware`
- 环境变量：`BESTA_FIRMWARE_DIR=C:\path\to\firmware`
- 界面内点击 **“选固件”** 按钮（或启动缺失时弹窗选择），会自动记住到 `state/firmware_dir.txt`
- 默认读取程序根目录下的 `./firmware/`

## 启动参数

```powershell
.\build\Release\besta_emu.exe `
  --profile ba709_512m `
  --scale 2 `
  --speed 1x `
  --firmware-dir C:\path\to\firmware `
  --sd-dir C:\path\to\sd_folder
```

可选参数：

- `--profile`：`ba707_512m` | `ba709_512m` | `ba709_1024m`
- `--scale`：`1` | `2` | `3`
- `--speed`：`0.5x` | `1x` | `2x` | `4x` | `max`
- `--firmware-dir <dir>`：固件根目录
- `--sd-dir <dir>`：启动时挂载为虚拟 `A:` 盘的目录
- `--auto-setup`：启动后自动跳过向导并进入桌面
- `--no-audio`：禁用音频输出

## 测试

```powershell
# 无固件时运行单元测试，并自动跳过集成测试
.\build\Release\besta_emu_test.exe

# 指定固件目录运行完整集成测试（校验原始固件 SHA-256 只读不变）
.\build\Release\besta_emu_test.exe --firmware-dir C:\path\to\firmware
```

## 基准对比工具

`tools/compare_bench.py` 可用于对比真机与模拟器的 `SYSBENCH.TXT` 报告：

```powershell
python tools/compare_bench.py real_sysbench.txt emu_1x.txt --labels Real EMU-1x
```

## 许可证

本项目依赖基于 QEMU 的 Unicorn Engine（GPL-2.0），采用 **GPL-2.0** 协议开源。
