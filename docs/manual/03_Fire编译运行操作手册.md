# Fibre 编译运行操作手册

**03 · [文档目录](00_文档简述目录.md)**

适用范围：本仓库 `master` 分支 `3a2e4dd1`，ODrive v3.x。文件名按要求保留 `Fire`，代码和命令中的名称为 **Fibre**。主流程使用 Windows x64、PowerShell 和 USB Native 接口。

Fibre 是 ODrive 主机和驱动板之间的对象通信库。电脑端编译得到 `libfibre-windows-amd64.dll`，由 Python 或 `odrivetool` 加载；板端服务随 ODrive 固件启动。运行时直接启动客户端即可，无需单独启动 Fibre 服务进程。

| 目标 | 操作顺序 | 成功标志 |
| --- | --- | --- |
| 用仓库自带库连接驱动板 | [1. 准备环境](#prepare) → [2. 快速运行](#quick) → [5. 连接设备](#device) | 能读取设备序列号、母线电压和轴状态 |
| 从 C++ 源码编译 Windows DLL | [1. 准备环境](#prepare) → [3. 编译 DLL](#build) → [4. 验证新库](#verify) → [5. 连接设备](#device) | 加载路径指向新库，版本显示 `0.1.4` |
| 在 Linux 上构建或修改板端服务 | [6. 其他构建方式](#other) | 生成 Linux `.so` 或 ODrive 固件镜像 |
| 编译、加载或连接失败 | [7. 故障排查](#trouble) | 区分编译器、Python、动态库和 USB 接口问题 |

<a id="prepare"></a>

## 1. 准备环境

### 1.1 确认目录与位数

打开 PowerShell，切换到工程根目录。在同一个窗口中按顺序执行后面的命令。若仓库位置不同，修改第一行即可。

```powershell
Set-Location -LiteralPath 'C:\WorkSpace\gitee\ODrive'
$repo = (Get-Location).Path
$src = Join-Path $repo 'Firmware\fibre-cpp'
$toolsDir = Join-Path $repo 'tools'
$dllName = 'libfibre-windows-amd64.dll'
python -c "import platform,struct,sys; print(sys.executable,sys.version); print(platform.system(),platform.machine(),struct.calcsize('P')*8)"
Get-Item "$toolsDir\odrive\pyfibre\fibre\$dllName" | Select-Object FullName,Length
```

预期平台为 `Windows AMD64 64`。直接运行只需要 64 位 Python 和仓库内置库。源码编译另外需要 64 位 MinGW-w64 工具链及 libusb 开发包。本机验证使用 Python 3.13.5、TDM-GCC 10.3.0 和 libusb 1.0.23。

### 1.2 创建独立工作目录和 Python 环境

```powershell
$work = Join-Path $env:TEMP ('odrive-fibre-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $work | Out-Null
Write-Host "工作目录: $work"
python -m venv "$work\venv"
$py = Join-Path $work 'venv\Scripts\python.exe'
& $py -m pip install pywin32 colorama
& $py -c "import win32console,colorama; print('terminal OK')"
```

`$py` 指向独立解释器，可直接调用，无需激活环境。记录 `$work` 的输出路径；重新打开窗口时重新执行 1.1，再将 `$work` 设为已记录的目录并重新定义 `$py`。下文使用标准 Python 交互终端；若需要 IPython 自动补全，可用 `& $py -m pip install ipython`，随后去掉 `--no-ipython`。

普通 USB 通信通过 C++ 的 libusb 后端完成。安装 `PyUSB` 不能替代编译需要的 `libusb.h` 和 `libusb-1.0.a`。本流程直接使用仓库的 [PyFibre](../../tools/odrive/pyfibre/fibre/)，不需要额外安装同名的 `fibre` 包。

<a id="quick"></a>

## 2. 快速运行仓库自带库

以下命令不需要连接驱动板。先查看 Python 包和动态库的实际路径，再检查命令行入口。

```powershell
$runTools = $toolsDir
& $py -B -c "import sys; sys.path.insert(0,sys.argv[1]); import odrive,fibre; from fibre import libfibre; print(odrive.__file__); print(fibre.__file__); print(libfibre.lib_path); print(libfibre.version)" $runTools
& $py -B "$runTools\odrivetool" --help
```

本提交自带的 Windows DLL 在本机报告 `0.1.1`。路径应指向仓库的 `tools\odrive\pyfibre\fibre\libfibre-windows-amd64.dll`。若只想使用现有库，直接进入[第 5 节](#device)。

`odrivetool --version` 显示工具包版本。确认底层库版本要读 `libfibre.version`，确认是否使用了自己编译的文件要读 `libfibre.lib_path`。

<a id="build"></a>

## 3. 从源码编译 Windows x64 DLL

### 3.1 检查工具链

这里直接用 `g++` 编译 USB 客户端。源文件和编译宏取自 [package.lua](../../Firmware/fibre-cpp/package.lua)、[Tupfile.lua](../../Firmware/fibre-cpp/Tupfile.lua) 和 [Windows 配置](../../Firmware/fibre-cpp/configs/windows-amd64.config)。这条路径无需 Tup、Docker 或 ARM 工具链。

```powershell
Get-Command g++,objdump,tar.exe,curl.exe | Select-Object Name,Source
g++ --version
g++ -dumpmachine
```

目标应为 `x86_64-w64-mingw32`。若找不到编译器，安装带 C++ 和 winpthreads 的 [MinGW-w64 工具链](https://www.mingw-w64.org/downloads/)，再把对应的 `bin` 目录加入当前终端的 `PATH`。本机使用 `C:\TDM-GCC-64\bin`。`arm-none-eabi-g++` 用于板端，不能生成 Windows DLL。

### 3.2 下载和解压 libusb

使用仓库 [Dockerfile](../../Firmware/fibre-cpp/Dockerfile) 指定的 [libusb 1.0.23 Windows 开发包](https://github.com/libusb/libusb/releases/download/v1.0.23/libusb-1.0.23.7z)。下面只提取头文件和 MinGW64 静态库。

```powershell
$archive = Join-Path $work 'libusb-1.0.23.7z'
curl.exe -fLsS 'https://github.com/libusb/libusb/releases/download/v1.0.23/libusb-1.0.23.7z' -o $archive
if ($LASTEXITCODE -ne 0) { throw 'libusb download failed' }
tar.exe -xf $archive -C $work include/libusb-1.0/libusb.h MinGW64/static/libusb-1.0.a
if ($LASTEXITCODE -ne 0) { throw 'libusb extraction failed' }
Get-Item "$work\include\libusb-1.0\libusb.h", "$work\MinGW64\static\libusb-1.0.a"
```

若本机 `tar.exe` 无法读取 `.7z`，用 7-Zip 解压到 `$work`，确保 `Get-Item` 能找到以上两个文件，注意不要多套一层文件夹。

### 3.3 编译和链接

整段复制到 PowerShell。输出写入 `$work`，原仓库自带的 DLL 保留。

```powershell
$dll = Join-Path $work $dllName
$flags = @(
    '-std=c++11', '-O2', '-shared', '-DWINPTHREAD_STATIC', '-DFIBRE_COMPILE',
    '-DFIBRE_ENABLE_SERVER=0', '-DFIBRE_ENABLE_CLIENT=1',
    '-DFIBRE_ALLOW_HEAP=1', '-DFIBRE_ENABLE_EVENT_LOOP=0',
    '-DFIBRE_ENABLE_LIBUSB_BACKEND=1',
    '-DFIBRE_ENABLE_TCP_CLIENT_BACKEND=0', '-DFIBRE_ENABLE_TCP_SERVER_BACKEND=0',
    '-DFIBRE_MAX_LOG_VERBOSITY=5', '-DFIBRE_DEFAULT_LOG_VERBOSITY=2',
    '-Iinclude', "-I$work\include\libusb-1.0"
)
$sources = @(
    'fibre.cpp', 'channel_discoverer.cpp', 'logging.cpp',
    'legacy_object_client.cpp', 'legacy_protocol.cpp',
    'platform_support/libusb_transport.cpp', 'libfibre.cpp'
)
Push-Location -LiteralPath $src
try {
    g++ @flags @sources "$work\MinGW64\static\libusb-1.0.a" -lpthread -static-libgcc -static-libstdc++ '-Wl,--version-script=libfibre.version' -o $dll
    if ($LASTEXITCODE -ne 0) { throw 'libfibre build failed' }
} finally {
    Pop-Location
}
Get-Item -LiteralPath $dll | Select-Object FullName,Length,LastWriteTime
objdump -p $dll | Select-String 'DLL Name|libfibre_get_version|libfibre_open_domain|libfibre_start_discovery'
```

检查 `objdump` 能否列出这三个 `libfibre_*` 导出符号。本机编译结果仅依赖 `ADVAPI32.dll`、`KERNEL32.dll`、`msvcrt.dll`。若其他 MinGW 版本列出 `libwinpthread-1.dll` 等额外依赖，运行时应提供该工具链匹配的 64 位 DLL。

这套配置启用客户端、堆分配和 USB 后端，事件循环由 Python 绑定提供。Windows 配置关闭两个 POSIX TCP 后端，因此 [PyFibre README](../../tools/odrive/pyfibre/README.md) 的 `tcp-client:address=localhost,port=14220` 示例不适用于这个 DLL。

<a id="verify"></a>

## 4. 在独立目录验证新库

### 4.1 准备可执行的工具副本

从仓库布局加载时，[libfibre.py](../../tools/odrive/pyfibre/fibre/libfibre.py) 依次查找 `tools/odrive/cpp/`、`Firmware/fibre-cpp/`、`tools/odrive/pyfibre/fibre/` 下的平台库文件。它不会自动搜索 `Firmware/fibre-cpp/build/`。用独立工具副本可避免把旧库误当成新库。

```powershell
$runTools = Join-Path $work 'tools'
New-Item -ItemType Directory -Path $runTools -ErrorAction Stop | Out-Null
Copy-Item -LiteralPath "$toolsDir\odrive" -Destination $runTools -Recurse -ErrorAction Stop
Copy-Item -LiteralPath "$toolsDir\odrivetool" -Destination $runTools -ErrorAction Stop
$stagedDll = Join-Path $runTools "odrive\pyfibre\fibre\$dllName"
Copy-Item -LiteralPath $dll -Destination $stagedDll -Force -ErrorAction Stop
```

在同一工作目录再次编译时，关闭使用该库的 Python 进程后，重新执行第 3.3 节和上面最后一条复制命令即可。

### 4.2 验证路径、版本和文件内容

```powershell
@'
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import odrive
from fibre import libfibre

loaded = Path(libfibre.lib_path).resolve()
print('Loaded:', loaded)
print('Version:', libfibre.version)
assert loaded == Path(sys.argv[2]).resolve()
assert loaded.read_bytes() == Path(sys.argv[3]).read_bytes()
assert str(libfibre.version) == '0.1.4'
print('DLL OK')
'@ | & $py -B - $runTools $stagedDll $dll
```

看到 `DLL OK`，说明加载的是刚编译并复制的文件。[libfibre.cpp](../../Firmware/fibre-cpp/libfibre.cpp) 当前声明版本 `0.1.4`，Python 绑定校验主、次版本为 `0.1`。自带库和新编译库均可通过此兼容性检查，因此仅凭 `import` 成功无法判断是否完成切换。

要切回原版，关闭当前客户端，设置 `$runTools = $toolsDir`，然后重新执行第 5 节。要切回临时编译版，设置 `$runTools = Join-Path $work 'tools'`。

<a id="device"></a>

## 5. 连接 ODrive 并读取数据

### 5.1 检查 USB Native 接口

1. 给 ODrive 正常供电，确认板卡运行应用固件，使用支持数据传输的 USB 线连接电脑。退出可能占用同一接口的 GUI 和其他客户端。
2. 在 Windows 设备管理器检查 `ODrive 3.x Native Interface (Interface 2)`，硬件 ID 应包含 `VID_1209`、`PID_0D32`。`Interface 0` 是 CDC 虚拟串口，能看见 COM 口不代表 Native 接口可用。
3. 如果 Native 接口驱动不匹配，按[仓库排障说明](../troubleshooting.rst)检查 WinUSB 或 libusb-win32。需要用 Zadig 绑定 WinUSB 时只选择 `Interface 2`，保留 CDC 串口驱动。

```powershell
Get-PnpDevice -PresentOnly | Where-Object InstanceId -Like 'USB\VID_1209&PID_0D32*' | Format-Table Status,FriendlyName,InstanceId
```

### 5.2 交互运行

```powershell
& $py -B "$runTools\odrivetool" shell --no-ipython
```

看到 `Connected to ODrive ... as odrv0` 后，在交互终端逐行执行：

```python
print(odrv0.serial_number)
print(odrv0.vbus_voltage)
print(odrv0.axis0.current_state, odrv0.axis1.current_state)
print(odrv0.axis0.encoder.pos_estimate)
from odrive.utils import dump_errors
dump_errors(odrv0, clear=False)
```

能读取序列号、母线电压和轴状态，说明已完成 USB 发现、对象解析和属性读取。用 `quit()` 退出，再运行下一节。以上操作只读，不需要开启电机闭环。

### 5.3 脚本运行：限时发现与只读查询

在 PowerShell 整段执行。`import odrive` 会优先引入仓库随附的 `fibre`。下面使用默认 USB 搜索条件，等待设备最多约 10 秒；多板时可在 `find_any()` 里另传 `serial_number` 字符串。

```powershell
@'
import sys
import threading
sys.path.insert(0, sys.argv[1])
import odrive
import fibre
from fibre import libfibre

print('Fibre:', libfibre.version, libfibre.lib_path)
cancel = fibre.Event()
timer = threading.Timer(10, cancel.set)
timer.start()
try:
    device = odrive.find_any(cancellation_token=cancel)
finally:
    timer.cancel()
if device is None:
    raise SystemExit('No matching ODrive within 10 seconds')
print('Serial:', device.serial_number)
print('Vbus [V]:', device.vbus_voltage)
print('Axis states:', device.axis0.current_state, device.axis1.current_state)
'@ | & $py -B - $runTools
```

本提交 [find_any()](../../tools/odrive/__init__.py) 的 `timeout` 分支使用 `min(0, 剩余时间)`，循环里没有按超时直接返回的判断。单独使用 `timeout=10` 可能持续等待。这里用 `threading.Timer` 触发 `fibre.Event` 取消发现；计时只覆盖查找设备，不覆盖连接后的属性读取。

### 5.4 直接使用 Fibre API

如果应用希望自行管理发现域，可用 [Domain](../../tools/odrive/pyfibre/fibre/libfibre.py) 直接访问对象。以下示例需已连接设备，`discover_one()` 会阻塞到发现对象为止。没有设备时优先使用上节限时脚本。

```powershell
@'
import sys
sys.path.insert(0, sys.argv[1])
import odrive
import fibre

with fibre.Domain(odrive.default_usb_search_path) as domain:
    board = domain.discover_one()
    print(board.serial_number, board.vbus_voltage)
'@ | & $py -B - $runTools
```

`odrive.default_usb_search_path` 为 `usb:idVendor=0x1209,idProduct=0x0D32,bInterfaceClass=0,bInterfaceSubClass=1,bInterfaceProtocol=0`。在 `with` 内完成远程对象访问，退出时关闭域。

<a id="other"></a>

## 6. 其他构建方式

### 6.1 Linux x86_64：构建 USB 客户端

以下为 Ubuntu/Debian 下的 Bash 命令，起始位置是仓库根目录。使用系统 libusb 开发包和 `pkg-config`，输出到独立工具副本。与 Windows 示例一样，只编译 USB 后端。

```bash
sudo apt-get install build-essential pkg-config libusb-1.0-0-dev python3
uname -m
pkg-config --modversion libusb-1.0
```

确认 `uname -m` 为 `x86_64` 后执行：

```bash
set -e
repo=$(pwd)
work=$(mktemp -d)
mkdir "$work/tools"
cp -R tools/odrive tools/odrivetool "$work/tools/"
cd Firmware/fibre-cpp
out="$work/tools/odrive/pyfibre/fibre/libfibre-linux-amd64.so"
g++ -std=c++11 -O2 -fPIC -shared -Iinclude -DFIBRE_COMPILE \
    -DFIBRE_ENABLE_SERVER=0 -DFIBRE_ENABLE_CLIENT=1 -DFIBRE_ALLOW_HEAP=1 \
    -DFIBRE_ENABLE_EVENT_LOOP=0 -DFIBRE_ENABLE_LIBUSB_BACKEND=1 \
    -DFIBRE_ENABLE_TCP_CLIENT_BACKEND=0 -DFIBRE_ENABLE_TCP_SERVER_BACKEND=0 \
    -DFIBRE_MAX_LOG_VERBOSITY=5 -DFIBRE_DEFAULT_LOG_VERBOSITY=2 \
    $(pkg-config --cflags libusb-1.0) \
    fibre.cpp channel_discoverer.cpp logging.cpp legacy_object_client.cpp \
    legacy_protocol.cpp platform_support/libusb_transport.cpp libfibre.cpp \
    -pthread -Wl,--version-script=libfibre.version $(pkg-config --libs libusb-1.0) -o "$out"
cd "$repo"
ldd "$out"
PYTHONPATH="$work/tools" python3 -B -c 'import odrive; from fibre import libfibre; print(libfibre.lib_path, libfibre.version)'
python3 -B "$work/tools/odrivetool" shell --no-ipython
```

`ldd` 不应出现 `not found`，版本应为 `0.1.4`。如果普通用户无法访问 USB，检查 [Linux udev 配置说明](../getting-started.rst)，配置后重新插拔驱动板。WSL 需要把 USB 设备接入 Linux 环境，单纯编译 `.so` 无法让它访问 Windows 侧设备。

### 6.2 板端服务与 Tup 构建

修改板端的属性、函数或协议处理逻辑时，按[固件开发指南](../developer-guide.rst)准备 ARM GCC、Make、Tup 和 Python 依赖。在 `Firmware/` 下复制 `tup.config.default` 为 `tup.config`，按实际板型设置 `CONFIG_BOARD_VERSION`，再执行 `make`。

- [Firmware/Tupfile.lua](../../Firmware/Tupfile.lua) 以 `enable_server=true`、`enable_client=false`、`allow_heap=false` 将 Fibre 编译进固件。输出在 `Firmware/build/ODriveFirmware.elf`、`.hex`、`.bin`。板端应用运行时会启动 USB Native 服务。
- [Firmware/Tuprules.lua](../../Firmware/Tuprules.lua) 默认跳过桌面动态库目标。`CONFIG_BUILD_LIBFIBRE=true` 用来额外构建主机库；仅编译板端服务无需开启。主机编译器、libusb 与目标平台的设置仍需正确。
- [Firmware/Makefile](../../Firmware/Makefile) 可把 `fibre-cpp/build/` 下匹配的库复制到 PyFibre 目录。相反，[fibre-cpp 子目录的 Makefile](../../Firmware/fibre-cpp/Makefile) 使用 `build-local`、`build-wasm`、`../python/fibre/` 和 `../js/`，与此仓库布局不一致。单独构建 Windows DLL 请使用第 3 节。

<a id="trouble"></a>

## 7. 故障排查

| 现象 | 处理方法 |
| --- | --- |
| `libusb.h: No such file or directory` | 确认 `-I` 指向直接包含 `libusb.h` 的目录，即 `$work\include\libusb-1.0`。 |
| `undefined reference to __imp_pthread_mutex_lock` | 本机 TDM-GCC 10.3 使用 `-DWINPTHREAD_STATIC` 重新编译，链接时保留 `-lpthread`。 |
| `multiple definition of pthread_mutex_*` | 检查是否同时链接静态 pthread 和 `-lwinpthread` 导入库。本机按第 3.3 节只使用 `-lpthread`。 |
| `WinError 193` / `WinError 126` | 前者先核对 Python 和 DLL 均为 64 位；后者用 `objdump -p` 查找缺失的依赖，确认运行库可加载。 |
| `Could not init terminal features` 或 `win32console` 未定义 | 在实际运行工具的 `$py` 环境中安装 `pywin32 colorama`。仅 `--help` 成功不足以证明交互终端能启动。 |
| 运行时仍显示 `0.1.1` | 检查 `$runTools`、`libfibre.lib_path`，确认已复制新 DLL 并重新启动 Python。 |
| `fatal: not a git repository`、工具版本 `0.0.0.dev` | 独立副本没有 Git 元数据，[version.py](../../tools/odrive/version.py) 可能无法取得工具版本。用第 4.2 节检查动态库本身。 |
| 只能看见 COM 口，或 `Could not claim interface` | 核对 Native Interface 2 的驱动，退出其他占用接口的客户端，确认设备不在 DFU 模式。 |
| 退出时出现 `Task was destroyed but it is pending!` | 本机在 Python 3.13 快速退出交互终端时观察到发现协程仍在等待。区分退出阶段提示与启动失败，重新运行限时脚本检查发现过程。 |

需要查看 USB 发现日志时，可在 PowerShell 启动客户端前设置 `FIBRE_LOG`。以下命令在客户端退出后恢复当前窗口原设置。

```powershell
$oldFibreLog = $env:FIBRE_LOG
try {
    $env:FIBRE_LOG = '4'
    & $py -B "$runTools\odrivetool" shell --no-ipython
} finally {
    $env:FIBRE_LOG = $oldFibreLog
}
```

**验证范围**：已在 Windows x64 验证仓库内置库加载、源码编译、导出符号、新 DLL 加载、交互终端启动及无匹配设备时取消发现。未连接实板读取属性；Linux 与板端构建步骤依据仓库源码整理，未在本机执行。
