<p align="right">
  <strong>简体中文</strong> · <a href="manual-build-and-flash.md">English</a>
</p>

# 手动编译与烧录速查

本文是面向人的单页流程：从 checkout 一路走到设备上运行，不依赖 AI agent。它只是速查入口，不是第二份事实源：环境安装、验证规则和数据策略仍以 [environment-setup.zh_CN.md](environment-setup.zh_CN.md)、[build-and-test.zh_CN.md](build-and-test.zh_CN.md) 和 [firmware-layout.zh_CN.md](firmware-layout.zh_CN.md) 为准。本文与这些文档冲突时，按那些文档执行，并回头修正本文。

## 前置条件

- **ESP-IDF v5.5.3**（ESP32-C3），已安装且可用。`idf.py --version` 必须输出 `ESP-IDF v5.5.3`。全新机器先看 [environment-setup.zh_CN.md](environment-setup.zh_CN.md)。
- 一根**能传数据的 USB 线**，不能是只供电的线。
- 当前用户有串口权限。Linux 通常是 `dialout` 组，改完后需要重新登录。
- 设备已连接到电脑。ESP32-C3 使用原生 **USB Serial/JTAG**，串口在 Linux 上通常显示为 `/dev/ttyACM*`，在 macOS 上为 `cu.usb*`。

烧录前关闭其他占用该串口的监视器、WebSerial 页面或 IDE 终端。

## 激活 ESP-IDF

激活只对当前 shell 生效。必须用 `source`（或前导点），不要直接执行 `export.sh`，否则当前 shell 仍未配置：

```bash
source <path-to-esp-idf-v5.5.3>/export.sh
idf.py --version
```

版本不是 `ESP-IDF v5.5.3` 就不要继续。其他版本应并行安装，不要覆盖。

## 编译固件

在仓库根目录，首选仓库门禁脚本。它会用受跟踪的默认配置在独立目录中构建，并校验合并镜像与分区布局：

```bash
./tools/validate.sh            # 仓库检查、主机测试、固件构建、布局校验
./tools/validate.sh --firmware # 只做固件构建与镜像/布局校验
./tools/validate.sh --static   # 只做仓库检查与主机测试
```

门禁通过后留下这些产物：

| 产物 | 用途 |
| --- | --- |
| `build/FoloToy-AI-Passport-full.bin` | 已验证的合并镜像，从 `0x0` 烧录 |
| `build/FoloToy-AI-Passport.bin` | 仅应用镜像，属于 `0x10000`，绝不能写到 `0x0` |
| `build/firmware/<sha256>/` | 调试包：ELF、MAP、bootloader、分区表和 `flash_args` |

开发迭代时可以用 `idf.py build` 增量编译，但它不是交付路径，且依赖本地被 Git 忽略的 `sdkconfig`。要烧录或交付的镜像请走门禁。

## 校验产物

不要烧录上一次或失败构建残留的文件。先校验调试包并记录身份：

```bash
python3 tools/archive_firmware.py verify build/firmware/<sha256>
sha256sum build/FoloToy-AI-Passport-full.bin
```

目录名、`manifest.json` 和打印出的哈希必须一致。保留该包中匹配的 ELF，供以后解析崩溃日志；不要拿另一次重新构建的 ELF 替代。

## 查找串口

```bash
# Linux
ls /dev/ttyACM* /dev/ttyUSB* 2>/dev/null
# macOS
ls /dev/cu.* 2>/dev/null
```

Windows 上用设备管理器，或在已激活的 ESP-IDF 环境中运行 `python -m serial.tools.list_ports -v` 查看端口列表。有多个端口时，先确认目标设备再写入；不要假设第一个端口就是对的。

## 烧录固件

### 方式 A：整体刷新

全新设备或有意做整片刷新时，使用已验证的合并镜像：

```bash
python -m esptool --chip esp32c3 -p <port> -b 460800 \
    write_flash 0x0 build/FoloToy-AI-Passport-full.bin
```

> [!WARNING]
> 合并镜像会填充各镜像之间的空隙，因此从 `0x0` 烧录可能**重置 NVS 与 PHY 数据**。已有 Wi-Fi 凭据、设置和应用记录可能丢失。需要保留的内容先导出。整片烧录不等于整片擦除，也不代表可以用 `erase-flash`。

### 方式 B：保留已有设置

NVS 状态必须保留时，只按配置偏移写入各组件镜像，不碰数据区域：

```bash
python -m esptool --chip esp32c3 -p <port> -b 460800 write_flash \
    0x0     build/firmware/<sha256>/bootloader/bootloader.bin \
    0x8000  build/firmware/<sha256>/partition_table/partition-table.bin \
    0x10000 build/firmware/<sha256>/FoloToy-AI-Passport.bin
```

使用前请确认：

- 从该包的 `manifest.json` 或 `flash_args` 核对偏移；自定义分区布局可能使用不同偏移。`flash_args` 只当数据看，绝不要当 shell 脚本执行。
- 设备上的分区布局与新分区表一致，保证保留下来的 NVS 区域正是新固件期望的位置。布局不一致时先停下，保存数据，或在用户明确同意后用方式 A。
- 不要执行“重新编译并烧录”的命令，静默替换掉刚校验过的产物。

### 方式 C：开发期增量烧录

在已激活环境且本地 `sdkconfig` 兼容时，可以用 `idf.py -p <port> flash` 快速迭代，但它不是交付或验收路径，不要用它生成发布镜像。

## 查看启动日志

```bash
idf.py -p <port> monitor
```

监视器打开时会复位设备。按 `Ctrl+]` 退出，交还端口前先释放串口。发生崩溃时，用已验证调试包中匹配的 ELF 解析日志，否则地址和行号可能对不上。

## 故障排查

| 现象 | 检查项 |
| --- | --- |
| `idf.py: command not found` | 在当前 shell 中用 `source .../export.sh` 激活正确的 ESP-IDF。 |
| 版本不是 `v5.5.3` | 停下；并行安装或激活 v5.5.3，不要用其他版本构建。 |
| 串口报 `Permission denied` | 把用户加入串口组，并重新登录。 |
| 找不到串口 | 确认线能传数据、设备已开机；VM 或 WSL 中检查 USB 转发。 |
| 串口被占用 | 关闭 `idf.py monitor`、WebSerial、IDE 终端和其他串口客户端。 |
| 烧录时 `Failed to connect` | 复查端口；板子需要时进入下载模式；找到原因后再重试。不要一上来就擦 Flash。 |
| 编译成功但运行旧行为 | 烧录内容与运行镜像不一致，或应用写到了错误偏移。重新校验调试包并烧录正确镜像。 |

## 汇报结果

不要把所有结论简化成“能用”，按下面几项分开汇报：

```text
Build: PASS / FAIL / NOT RUN
Host tests: PASS / FAIL / NOT RUN
Device tests: PASS / FAIL / NOT RUN
Unverified: remaining board, instrument, or user checks
```

编译通过、启动日志干净都不等于真机验收。屏幕显示、音频质量、按键行为、射频表现和睡眠电流仍需在设备上实测。适用的验收矩阵见[硬件指南](../../hardware-design/AI_HARDWARE_DEVELOPMENT_GUIDE.md)，数据影响见[烧录与已存数据](firmware-layout.zh_CN.md#烧录与已存数据)。
