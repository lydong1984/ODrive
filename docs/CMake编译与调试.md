# ODrive 固件 CMake 编译与调试

在仓库根目录打开 PowerShell，或在 VS Code 打开 `ODrive_Workspace.code-workspace`。`Debug` 和 `Release` 编译 STM32F405RG 的 ODrive v3.x 固件。CMake 直接调用 ARM GCC 和 Python 接口生成器，无需启动 Tup。原 `Firmware/Makefile` 可继续单独使用。

**STM32F407VET6 核心板请选 `F407VE-Debug`**。该预设构建系统启动、D2/D3 指示和六路互补 SVPWM，不需要 Python 接口生成器。参见[核心板上板说明](STM32F407VET6移植方案.md)和[七路信号接线与测量](STM32F407VET6六路互补SVPWM说明.md)。以下原板配置适用于 STM32F405RG。

## 首次准备

需要 CMake 3.24 以上、Ninja、Arm GNU Toolchain（含 `arm-none-eabi-g++`）和 Python 3。在新检出的工程中先创建本地 Python 环境：

```powershell
python -m venv out\venv
.\out\venv\Scripts\python.exe -m pip install PyYAML Jinja2 jsonschema
```

[环境配置](../cmake/environment.cmake) 优先查找参考工程的 STM32CubeIDE 1.18.1 工具链、`C:/Tools/ninja-win` 和 `C:/Program Files/SEGGER/JLink_V812a`。可在配置命令中用 `-DARM_BIN=...`、`-DCMAKE_MAKE_PROGRAM=...`、`-DJLINK_DIR=...` 和 `-DODRIVE_PYTHON=...` 分别指定编译器目录、Ninja 文件、J-Link 目录和 Python 解释器。切换编译器时使用 `cmake --fresh --preset Debug` 并带上所需参数。

## 选择板型并编译

默认板型为 `v3.6-56V`，与仓库 CI 一致。**烧录前按实板选择板型和电压**。两个预设分别缓存 `ODRIVE_BOARD`，不读取 `Firmware/tup.config`。

```powershell
cmake --preset Debug -DODRIVE_BOARD=v3.6-56V
cmake --build --preset Debug
cmake --preset Release -DODRIVE_BOARD=v3.6-56V
cmake --build --preset Release
```

可选值为 `v3.1`、`v3.2`、`v3.3`、`v3.4-24V`、`v3.4-48V`、`v3.5-24V`、`v3.5-48V`、`v3.6-24V`、`v3.6-56V`。例如改用 24 V 的 v3.6 板，需把对应配置命令改为 `-DODRIVE_BOARD=v3.6-24V` 并重新构建。

| 预设 | 编译选项 | 产物目录 |
| --- | --- | --- |
| Debug | `-Og -g3` | `out/Debug/bin/` |
| Release | `-O2 -ggdb -fomit-frame-pointer -falign-functions=16` | `out/Release/bin/` |

`ODriveFirmware.elf` 用于调试和 J-Link 下载，`.hex` 和 `.bin` 用于其他烧录工具，`.map` 用于分析内存分配。生成的 Fibre 头文件和版本源文件位于各预设的 `Firmware/autogen/`，编译数据库为对应预设目录下的 `compile_commands.json`。版本沿用 `tools/odrive/version.py`，没有匹配的固件 Git 标签时显示 `0.0.0-dev`。

## VS Code 和 J-Link

1. 在 VS Code 中打开仓库根目录或 `ODrive_Workspace.code-workspace`，安装推荐的 CMake Tools、C/C++ 和 Cortex-Debug。确认集成终端里可以运行 `cmake --version`。
2. 按 `Ctrl+Shift+P`，执行 `CMake: Select Configure Preset`，选择 `ODrive Debug / FLASH` 或 `ODrive Release / FLASH`。首次调试建议选 Debug。
3. 按 `Ctrl+Shift+B` 执行默认的 `Build`。任务先运行 `Configure` 创建或更新缓存，成功后再增量编译 `firmware`。第一次编译不需要预先创建 `CMakeCache.txt`。

工作区任务用 `${command:cmake.activeConfigurePresetName}` 读取当前配置预设名，再调用同名构建预设。`Rebuild`、`Clean` 和 `Flash (J-Link)` 也使用该配置。切换预设后，F5 使用对应目录的 ELF。

### 排查 `missing CMakeCache.txt`

如果终端显示 `cmake --build  --config Debug`，说明 `--build` 后面的目录参数为空。即使 `out/Debug/CMakeCache.txt` 已存在，旧任务也会报错。执行 `Developer: Reload Window`，重新选择配置预设，再按 `Ctrl+Shift+B`。以 Debug 为例，新任务应依次执行以下命令，也可以在仓库根目录直接运行：

```powershell
cmake --preset Debug
cmake --build --preset Debug --target firmware
```

第一条命令应显示构建目录 `out/Debug`。如果配置失败，先处理该命令报告的工具链或 Python 依赖错误，再重新编译。

### J-Link 下载与调试

J-Link 默认使用 `STM32F405RG`、SWD、1000 kHz。`ODrive: Launch (J-Link)` 先编译并下载固件，运行到 `main`；`ODrive: Attach (J-Link)` 连接正在运行的目标，需选择与板上固件一致的 ELF。

命令行烧录使用 `cmake --build --preset Debug --target flash`，完成后会复位并运行。只想检查命令时使用 `cmake --build --preset Debug --target flash -- -n -v`，不会访问硬件。  
已按照 `ChibiOS_STM32G4_VESC` 参考工程完成 ODrive 的 CMake 编译环境搭建，**Debug 和 Release 均已实际编译通过**。

| 配置项 | 当前配置 |
|---|---|
| 构建系统 | CMake + Ninja |
| 编译工具链 | STM32CubeIDE ARM GCC 13.3.1 |
| 目标芯片 | STM32F405RG |
| 默认板型 | ODrive v3.6-56V，可切换 |
| 调试器 | J-Link / SWD / 1000 kHz |
| 输出格式 | ELF、HEX、BIN、MAP |

**编译方式**

在工程根目录执行：

```powershell
cmake --preset Debug
cmake --build --preset Debug

cmake --preset Release
cmake --build --preset Release
```

也可以直接打开 [ODrive_Workspace.code-workspace](C:/WorkSpace/gitee/ODrive/ODrive_Workspace.code-workspace)，通过 VS Code 操作：

- `Ctrl+Shift+B`：编译固件。
- `F5`：J-Link 下载并调试。
- `Attach (J-Link)`：连接运行中的目标。
- `Flash (J-Link)`：烧录固件。

**编译产物**

- [Debug 固件目录](C:/WorkSpace/gitee/ODrive/out/Debug/bin) — BIN 376,464 字节。
- [Release 固件目录](C:/WorkSpace/gitee/ODrive/out/Release/bin) — BIN 347,640 字节。

已同步生成 [CMake编译与调试操作说明.md](C:/WorkSpace/gitee/ODrive/docs/CMake编译与调试.md)。

当前修改位于 `ODriver-develop` 分支，尚未提交。已验证编译及烧录命令配置，未进行实板烧录。  
已修复 VS Code 的 `Build` 编译任务。原来的错误是 `--build` 后缺少构建目录，导致 CMake 无法找到已有的 `CMakeCache.txt`。

已修改 [tasks.json](C:/WorkSpace/gitee/ODrive/.vscode/tasks.json)，编译前自动配置 CMake，并使用对应的 Debug 或 Release 预设。

**请在 VS Code 中重新操作：**

1. 按 `Ctrl+Shift+P`，执行 `Developer: Reload Window`。
2. 执行 `CMake: Select Configure Preset`，选择 `ODrive Debug / FLASH`。
3. 按 `Ctrl+Shift+B` 编译。

已在终端验证新任务对应的命令，Debug、Release 均编译通过。未进行实板烧录。

操作说明已更新至 [CMake编译与调试.md](C:/WorkSpace/gitee/ODrive/docs/CMake编译与调试.md:36)。本次修复位于 `ODriver-develop` 分支，尚未提交。
