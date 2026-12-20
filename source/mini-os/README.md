# MiniOS — x86 32 位裸机 FAT12 操作系统

MiniOS 是一个面向 BIOS/MBR 与传统 PC 虚拟机的 32 位裸机实验系统，同时附带 64 位 UEFI 引导加载器 `BOOTX64.EFI`（BIOS 与 UEFI 共用同一个 32 位内核）。它使用 NASM 汇编和 freestanding C 编写，不依赖主机 libc，包含 MBR、保护模式切换、256 项 IDT、VGA 文本输出、PS/2 键盘轮询、ATA PIO 磁盘驱动、FAT12 驱动和简易 Shell。

交付目录中已经包含编译好的：

- `build/mini-os.raw`：16 MiB 原始硬盘镜像，可直接给 QEMU 使用。
- `build/mini-os.vhdx`：由 `qemu-img` 转换生成的固定大小 VHDX，可导入 Hyper-V 第一代虚拟机。

## 1. 功能清单

- BIOS 引导，MBR 位于 LBA 0；UEFI 引导时由 FAT16 C: 盘内的 `\EFI\BOOT\BOOTX64.EFI` 加载同一份 32 位内核。
- MBR 内含两个主分区表项，分别模拟 C 盘和 D 盘。
- MBR 通过 INT 13h 扩展读取把内核从 LBA 1 加载到 `0x10000`。
- 启用 A20、加载 GDT、切换到 32 位保护模式。
- 建立完整 256 项 IDT；所有中断/异常统一进入同一个 C 处理函数。
- 任意中断或异常触发后：
  1. 在 VGA 文本缓冲区输出 `!!! TRAP OCCURRED, REBOOTING !!!`；
  2. 通过 8042 键盘控制器端口 `0x64` 写入 `0xFE` 重启。
- 内置 Shell：
  - `C:` / `D:`：切换盘符；
  - `cd <目录>`：进入目录，`cd ..` 返回上一级；
  - `dir`：列出当前目录；
  - `read <文件名>` / `type <文件名>`：读取文本文件；
  - `write <文件名> <内容>`：新建或覆盖写入文本文件；
  - `echo <文本>`：输出文本；`echo <文本> > <文件>` 新建/覆盖文件，`>>` 追加；
  - `copy con <文件名>`：逐行输入文本，按 `Ctrl+Z` 结束并保存；
  - `edit <文件名>`：DOS 风格全屏文本编辑器，支持方向键、退格、回车、`Ctrl+S` 保存、`Ctrl+Q` 退出；
  - `cls`：清屏；`ver`：显示版本；
  - `exit`：通过 ACPI/`0x604` 关机；
  - `trap`：测试命令，执行 `int 0x80`，用于验证 IDT 和重启流程；
  - `help`：显示帮助。
- Windows CMD 风格 `.bat` 批处理解释器（v2.1 起，详见第 15 节）：
  - `REM`/`::` 注释、行首 `@` 抑制回显、`@echo off/on`、`pause`、`echo.`；
  - `:label` + `goto`（含 `goto :eof`）、`call file.bat args` 嵌套调用与参数恢复；
  - `set VAR=value` / `set VAR=` 删除 / `set` 列出，`%VAR%` 展开，内置 `%CD%`、`%RANDOM%`、`%ERRORLEVEL%`；
  - 脚本参数 `%0..%9`、`%*`，`shift`；
  - `if [not] exist <文件或目录>`、`if [not] defined <变量>`、`if [not] errorlevel N`、`if [not] "<a>"=="<b>"`，支持嵌套；
  - `for %%i in (a b c)` 列表、`for %%f in (*.TXT)` 通配符、`for /l %%i in (起,步,止)` 数字循环、`for /d %%d in (*)` 只枚举目录；
  - `exit /b N` 结束当前脚本并设置 errorlevel；
  - （v2.2）`&` / `&&` / `||` 连接符、`|` 管道 + `find`/`findstr`/`sort`/`more`、
    `( ... )` 多行代码块、`if ... else`、`for /f`（含 `usebackq`）、`set /a`、`set /p`、
    `!VAR!` 延迟扩展、`%~dp0` 等路径修饰符；
  - 交互命令行也支持 `set` 与 `%VAR%` 展开。
- 两个 FAT12 主分区：
  - C: 起始 LBA 2048，大小 12288 扇区（6 MiB）；
  - D: 起始 LBA 14336，大小 12288 扇区（6 MiB）。
- FAT12 支持目录遍历、文件读取、新建文件、覆盖写入和 FAT 链更新。
- 字符串、内存、打印、端口 IO、磁盘 IO 等基础功能均自行实现。

## 2. 目录结构

```text
mini-os/
├── README.md
├── Makefile
├── build.bat
├── src/
│   ├── mbr.asm             # MBR、INT13h 加载、GDT、保护模式切换
│   ├── kernel_entry.asm    # 32 位内核入口和栈
│   ├── idt.asm            # 256 个中断桩和公共汇编入口
│   ├── idt.c              # IDT 表初始化和统一 C 处理函数
│   ├── kernel.c           # 内核主函数
│   ├── shell.c            # 简易 Shell 和 CMD 风格文件命令
│   ├── editor.c/.h        # DOS 风格全屏文本编辑器
│   ├── fat12.c/.h         # FAT12 只读/写入驱动
│   ├── ata.c/.h           # ATA PIO LBA28 磁盘读写
│   ├── keyboard.c/.h      # PS/2 键盘轮询、特殊键和行输入
│   ├── vga.c/.h           # VGA 80x25 文本输出
│   ├── system.c/.h        # 8042 重启和 ACPI/0x604 关机
│   ├── string.c/.h        # 自实现字符串/内存函数
│   ├── compat/            # freestanding stdint.h/stddef.h 最小兼容头
│   ├── ports.h            # inb/outb/insl/outsl
│   └── kernel.ld          # 内核链接脚本
├── tools/
│   ├── make_fat12.py      # 生成 FAT12 分区镜像并写入初始文件
│   └── build_image.py     # 组装 MBR、内核、FAT 分区和 raw 镜像
└── build/
    ├── mini-os.raw        # 已编译 raw 调试镜像
    └── mini-os.vhdx       # 已转换 VHDX 交付镜像
```

## 3. 构建依赖

### Linux / WSL

需要：

- `nasm`
- `gcc`，支持 `-m32`
- `ld` / `objcopy`
- `python3`
- `qemu-img`
- 可选：`qemu-system-i386`，用于本地验证

Ubuntu/Debian 安装示例：

```bash
sudo apt update
sudo apt install nasm gcc-multilib binutils python3 qemu-utils qemu-system-x86
```

构建：

```bash
make clean
make
```

产物：

```text
build/mini-os.raw
build/mini-os.vhdx
```

### Windows

在 Windows 上需要先安装并加入 PATH：

- NASM
- GCC/MinGW-w64 或其他支持 32 位 freestanding 编译的工具链
- Python 3
- QEMU for Windows，其中包含 `qemu-img.exe`

然后执行：

```bat
build.bat
```

> 说明：本项目的 Windows 批处理按常见命令行工具链编写。若使用 MSYS2/MinGW，建议在 MSYS2 环境中运行 `make`；若使用原生 `cmd.exe`，请确保 `gcc`、`nasm`、`python`、`qemu-img` 均在 PATH 中。

## 4. QEMU 验证

### 图形窗口模式

```bash
qemu-system-i386 -m 64M \
  -drive format=raw,file=build/mini-os.raw,if=ide,index=0
```

也可以使用：

```bash
make run
```

### 无图形串口模式

```bash
qemu-system-i386 -m 64M -nographic \
  -drive format=raw,file=build/mini-os.raw,if=ide,index=0
```

进入 Shell 后可尝试：

```text
dir
read HELLO.TXT
type HELLO.TXT
cd DIR
dir
read NOTE.TXT
cd ..
D:
dir
read DATA.TXT
C:
write TEST.TXT hello from shell
echo echo-created > ECHO.TXT
echo appended-line >> ECHO.TXT
type ECHO.TXT
copy con COPY.TXT
hello from copy con
Ctrl+Z
edit EDIT.TXT
```

`copy con` 会进入逐行输入模式；输入若干行后，在新行按 `Ctrl+Z` 保存。
`edit` 打开全屏编辑器：方向键移动，`Backspace` 删除，`Enter` 换行，
`Ctrl+S` 保存，`Ctrl+Q` 退出；有未保存修改时需要再按一次 `Ctrl+Q` 确认。

输入 `trap` 后，系统应显示红色提示：

```text
!!! TRAP OCCURRED, REBOOTING !!!
```

随后通过 8042 控制器重启。

输入 `exit` 后，系统会向 `0x604` 写入 ACPI 关机值。QEMU 通常会关闭虚拟机；若 QEMU 窗口仍停留，可直接关闭 QEMU 窗口。

## 5. Hyper-V 第一代虚拟机导入步骤

1. 打开 Hyper-V 管理器。
2. 选择“新建 → 虚拟机”。
3. 名称随意，例如 `MiniOS-Gen1`。
4. 代数选择 **第一代（Generation 1）**。项目仍保留 BIOS/MBR 启动，第一代可直接启动；如要尝试第二代（UEFI），请关闭 Secure Boot，镜像中已内置 `\EFI\BOOT\BOOTX64.EFI`（第二代未在真实 Hyper-V 上实测，详见文末 UEFI 一节）。
5. 内存建议 64 MB 或更高。
6. 网络可选择“未连接”，本系统不依赖网络。
7. 连接虚拟硬盘时选择“使用现有虚拟硬盘”，浏览并选择：

   ```text
   build/mini-os.vhdx
   ```

8. 完成创建后启动虚拟机。
9. 如果 Hyper-V 提示磁盘或启动顺序问题，进入虚拟机设置，确认 IDE 控制器上挂载了该 VHDX，并将该硬盘设为第一启动设备。

VHDX 内部仍是 MBR 分区表和 FAT12 分区，因此不需要额外转换为 VHD。

> 验证说明：本交付包已在 Linux QEMU 6.2 中验证 raw 与 VHDX 均可启动，并测试了 `dir`、`read`、`cd ..`、`D:`、`write`、`trap` 和 `exit`。当前构建环境无法运行 Hyper-V，因此上面的 Hyper-V Gen1 导入步骤是按第一代虚拟机/BIOS/MBR 标准流程编写的，未在真实 Hyper-V 主机上实测。

## 6. 磁盘布局

| 区域 | LBA | 说明 |
|---|---:|---|
| MBR | 0 | 引导代码、分区表、`0x55AA` |
| 内核 | 1–128 | 最多 64 KiB，实际内核远小于此 |
| C: FAT12 | 2048–14335 | 6 MiB，主分区，类型 `0x01` |
| D: FAT12 | 14336–26623 | 6 MiB，主分区，类型 `0x01` |
| 剩余空间 | 26624–32767 | 未使用 |

MBR 分区表项中的 CHS 字段只作兼容填充，实际磁盘访问使用 LBA28。

## 7. FAT12 实现说明

- 每个分区：
  - 512 字节/扇区；
  - 4 扇区/簇；
  - 1 个保留扇区；
  - 2 份 FAT；
  - 224 个根目录项；
  - 9 个 FAT 扇区；
  - 总容量 12288 扇区。
- 内核通过 ATA PIO 直接读写 IDE 硬盘，不依赖 BIOS 磁盘中断。
- FAT 缓存只缓存一个 FAT 扇区；写入时会自动刷回。
- 新建文件优先使用根目录空闲项；当前版本支持在根目录和已有子目录中读写。
- 覆盖写入时会释放旧 FAT 链，再分配新链并更新目录项。
- 文件名按 FAT12 8.3 格式处理，例如 `HELLO.TXT`、`NOTE.TXT`。
- `edit` 编辑器最多支持 100 行、每行 79 个可见字符、文件总长 8192 字节；
  它使用固定静态缓冲区，不依赖主机 libc 或动态内存分配。

## 8. 稳定性与兼容性说明

- 开发顺序上先保证 FAT12 只读和目录遍历，再实现写入；写入路径使用读-改-写和 FAT 缓存刷盘。
- QEMU 使用 IDE 硬盘和传统 BIOS，是本项目的主要验证环境。
- Hyper-V 第一代虚拟机同样使用 BIOS/MBR 和传统 IDE 兼容路径，VHDX 由 `qemu-img` 生成。
- `exit` 使用 QEMU/传统虚拟机常见的 ACPI PM1a 端口 `0x604`。真实物理机的 ACPI 实现、PM1a 端口和 SLP_TYP 可能不同，因此真机关机兼容性不保证；这是裸机实验系统的已知限制。
- 8042 重启在 QEMU 和常见传统虚拟机上可用；部分真机或特殊虚拟机可能需要额外的键盘控制器复位序列。

## 9. 已知限制

- 不支持长文件名（LFN），只支持 FAT12 8.3 短文件名。
- 不支持 FAT32/exFAT/NTFS。
- 不支持动态扩展分区或多分区之外的磁盘。
- 不支持网络、图形界面、USB 键盘和鼠标。
- 中断处理程序统一重启，因此当前 Shell 不开启可屏蔽中断，键盘采用轮询方式。

## 12. 开机自动检查更新（v1.7，内核自己走 HTTPS）

从 v1.6 起内核自带完整 HTTPS 客户端，开机时由内核自己访问 GitHub 比对版本，不依赖任何宿主脚本。

- 启动顺序：网卡初始化 → DHCP 拿地址 → DNS 解析 `raw.githubusercontent.com` → **TLS 1.2 握手** → 拉取
  `/ceshidarui/MiniOS-Update/main/update.txt` → 与内核内置版本比较。
- 版本不同则提示 `newer build found ... [Y/N]`（20 秒超时，默认 N）。
- 按 Y 后：下载 `kernel.bin` → SHA-256 校验 → 只重写 MBR 的扇区数字段（`0x1B0`）和 LBA 1..n 内核区。
  **C: / D: 两个 FAT12 分区一个字节都不动**，用户自己的文件始终保留。
- 手动触发：`update`（默认 GitHub）、`update https://主机/路径/update.txt`、`update host:port/path`（明文 HTTP，调试用）。

清单格式（仓库根目录 `update.txt`）：

```json
{"latest":"1.7","kernel":"kernel.bin","sha256":"<kernel.bin 的 SHA-256>"}
```

### TLS 实现范围

- 密码学全部自写、无外部库：AES-128-GCM（`src/aes.c`）、NIST P-256 的 ECDH/ECDSA（`src/p256.c`）、
  RSA-2048 PKCS#1 v1.5 验签（`src/rsa.c`，Montgomery 模幂）。
- 两个套件：`TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 (0xC02B)` 与
  `TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256 (0xC02F)`，都走 P-256 曲线。
  GitHub 实际用的是 RSA-2048 证书，所以 0xC02F 这条是必须的。
- 证书处理：校验有效期（读 CMOS RTC）、校验证书 SAN 中的域名/IP、用叶证书公钥验 `ServerKeyExchange` 签名。
- SAN 支持通配符（`*.example.com` 只匹配一级子域）。
- **暂不校验证书链到根 CA**（不做信任锚）。也就是说握手能防窃听，但挡不住"中间人用自己的证书冒充"。
  要更强需要再加证书链验签或 SPKI pinning。
- 如果证书解析、签名都过了但域名对不上（典型是公司/运营商在做 HTTPS 代理），开机检查会打印
  `证书和域名不匹配` 并跳过本次检查；手动运行 `update` 时才会问你要不要继续。

### 已验证

- AES-GCM：FIPS-197 / NIST GCM 官方向量全部通过。
- P-256：ECDH 共享密钥、ECDSA 验签、坏签名/坏点拒绝全部通过。
- TLS 客户端：本机 `openssl s_server`（自签 ECDSA P-256 证书）握手 + HTTP 200 全部通过。
- QEMU 内整链路：`update https://10.0.2.2:8444/update.txt` → 握手 → 下载 97 KB → SHA-256 校验 → 重写 190 扇区，C:/D: 前后逐字节比对未变。

## 13. 重命名与内置 C 解释器（v1.8）

### ren：改文件名、改后缀

- `ren A.TXT B.TXT`：只覆盖目录项前面的 11 字节文件名，属性、首簇、文件大小、
  数据区和 FAT 链完全不动，所以改名不搬数据、不丢内容。
- `ren A.TXT .BAK`：新名字以点开头时只换扩展名，主名保留，结果是 `A.BAK`。
- 源文件不存在报 `not found`；目标已存在（大小写不敏感，按 8.3 归一化后比较）报
  `already exists`；`.` 和 `..` 拒绝改名。
- 实现：`fat12.c` 新增 `fat_rename()`，和 `del` 复用同一套 `fat_find_entry` 定位逻辑，
  读一个扇区、改 11 字节、写回、刷 FAT 缓存。

### cc：直接执行 C 源代码

`cc HELLO.C` 把文件读进 10KB 的静态缓冲区，依次做词法分析、递归下降语法分析，
建成语法树后由树遍历解释器直接执行，不生成机器码、不经过汇编器。

- 支持的类型只有 `int`（`char` 当 `int` 用）。
- 运算符：`= += -= *= /= %=`、`?:`、`|| && | ^ &`、`== != < <= > >=`、`<< >>`、
  `+ - * / %`、一元 `- ! ~`、前后缀 `++ --`。
- 语句：`if/else`、`while`、`for`、`break`、`continue`、`return`、复合块，
  `//` 与 `/* */` 注释。
- 函数：最多 6 个 int 参数，支持递归（深度上限 24 层）。
- 输出：`printf`（`%d %x %c %s %%`，支持简单宽度如 `%5d`）、`putchar`、`puts`。
- 不支持：指针、数组、结构体、浮点、预处理指令、多文件链接。
- 出错带行号，例如 `cc: expression expected (line 7)`，不会把内核带崩。

C: 盘预置了 `HELLO.C`（递归 fib、循环求和、三目运算符）和 `REN.BAT`
（`echo > A.TXT` → `ren A.TXT B.TXT` → `ren B.TXT .BAK` → `del`）两个演示文件。

解释器所有缓冲都是静态的：1024 个语法树节点、24 个函数、每个函数 16 个变量、
32 个字符串字面量。内核对 VGA 显存（`0xA0000`）下方有硬性约束，
`tools/check_layout.py` 在每次构建时检查 `.text/.data/.bss` 的结束地址，
一旦越过 `0x9C000` 就构建失败，避免 bss 清零把显存清空。

`tools/test_ren_cc.py` 用 QMP 驱动 QEMU 自动验证：改名、改后缀、重名冲突、
`cc HELLO.C` 的输出、`cc` 读不到文件、`run REN.BAT`，全部断言通过。

## 14. DEC 21140 (tulip)：Hyper-V 第一代怎么联网（v1.9）

Hyper-V 里那两种网卡不是一回事：

- **“网络适配器”**（默认那个）是合成网卡，走 VMBus，Guest 必须装 Hyper-V 集成服务
  （Linux 的 `hv_netvsc`、Windows 的 `netvsc`）才看得见。裸机内核没有 VMBus，
  这张卡在 PCI 总线上根本不存在。
- **“旧版网络适配器”** 才是模拟真实硬件的卡，芯片是 **DEC 21140（tulip）**，
  PCI ID `1011:0009`，能被裸机用普通 PCI 驱动直接驱动。

v1.9 新增 `src/tulip.c`：

- CSR 寄存器按 `csr << 3` 访问，I/O 空间和内存空间两种 BAR 都支持
  （QEMU 的模型是 BAR1 走 I/O，Hyper-V 旧版适配器也走 I/O）。
- 描述符：4 个 32 位小端字段（status / control / buf1 / buf2），stride 16 字节。
  6 个接收描述符 × 1600 字节缓冲，2 个发送描述符 × 1600 字节。
- MAC 地址通过 93C46 串行 EEPROM 读（CSR9 的 CS/SK/DI/DO 四根线，start 位
  `0,1` + READ 操作码 `10` + 6 位地址），读失败时退回固定 MAC 并在串口告警。
- 启动时先发一个 192 字节的 setup frame 装满 16 个过滤器项（自己的 MAC +
  广播），同时打开混杂模式（CSR6.PR），避免单播被过滤掉。
- 中断全部屏蔽，纯轮询；和 RTL8139 共用 `nic.h` 接口，上层协议栈一行没改。

另外补了一句以前缺的提示：找不到受支持网卡时，开机检查不再静默跳过，而是打印

```
update: no supported network card, boot check skipped.
update: type netinfo to see what the kernel found.
```

**验证范围（说清楚）**：在 QEMU 的 `-device tulip` 模型上实测通过——DHCP 拿到地址、
`ping 10.0.2.2` 有回应、TLS 握手完成、读到 `remote v1.8, local v1.8` 判定已是最新。
RTL8139 路径做了同样的回归，全部通过。真实 Hyper-V 主机上没有测试环境，
没有实机验证过；如果 Hyper-V 上有问题，先看串口/屏幕有没有
`NIC: DEC 21140 (Hyper-V legacy adapter) ready`。

两点补充：

- 更新请求现在**最多重试 3 次**（失败会打印 `update: retrying...`）。真实网络里偶尔会
  撞上一次超时或连接被重置，以前一次失败就放弃，现在会自动再试。
- **先有鸡还是先有蛋**：v1.7 / v1.8 的内核里没有 tulip 驱动，所以一台只接了
  “旧版网络适配器”的 Hyper-V 虚拟机**没法靠自更新升上来**——它连网都连不上。
  解决办法是先手动换一次 v1.9 的 vhdx，之后每次开机就能自己检查更新了。
  （接 RTL8139 的机器，比如 QEMU/VMware/VirtualBox 或真卡，v1.7/v1.8 可以直接自更新到 1.9。）

### v1.9.1：Hyper-V 上 DHCP 拿不到地址的修正

v1.9 在 QEMU 里一切正常，但拿到真 Hyper-V 上一跑，网卡认出来了、DHCP 却一直
`no DHCP offer`。原因是 CSR6 少配了两位：

- **SF（store-and-forward，bit21）**：21140 默认按“发送阈值”工作，阈值没到就
  不往外推。DHCP 的 342 字节小包卡在 FIFO 里永远发不出去。QEMU 的 tulip 模型
  根本不实现这个阈值，所以模拟器里看不出问题。
- **FD（full duplex，bit9）**、**HBD（bit0，关掉心跳检测）**：21140 在 10BaseT
  下会因为心跳检测“失败”把链路判死。

改成 `CSR6 = HBD | ST | SR | PR | FD | SF` 之后，Hyper-V 第一代 + 旧版适配器上：
`DHCP OFFER: 192.168.1.205 from 192.168.1.1` → `DHCP ACK` → DNS 解析 → TLS 握手。

顺带加了两处诊断，出问题能一眼看出卡在哪：

- 开机那行直接打印 MAC：`NIC: DEC 21140 (Hyper-V legacy adapter) ready, MAC 00:15:5D:...`
- DHCP 失败时打印 `nic: rx frames / tx frames / tx timeouts / csr5`。

**已知限制**：Hyper-V 上的 93C46 EEPROM 读不出来，内核会退回固定 MAC
`52:54:00:12:34:56`。固定 MAC 跟 Hyper-V 分配给这块网卡的 MAC 不一样，虚拟交换机会
把源 MAC 不符的帧丢掉，所以必须给这个适配器打开 **MAC 地址欺骗**：

```powershell
Set-VMNetworkAdapter -VMName "你的虚拟机名" -Name "旧版网络适配器" -MacAddressSpoofing On
```

### v1.9.2：开机检查更新支持多镜像回退

`raw.githubusercontent.com` 在很多网络下会在 TLS 握手途中被掐断（屏幕上就是
`connection closed during handshake`），这不是内核的问题。现在默认检查会按顺序试：

1. `raw.githubusercontent.com`（原始，最新）
2. `cdn.jsdelivr.net/gh/ceshidarui/MiniOS-Update@main/`（CDN，可能有最长 12 小时缓存）
3. `ghfast.top/https://raw.githubusercontent.com/...`（反代，实时）
4. `gh-proxy.com/https://raw.githubusercontent.com/...`（反代，实时）
5. `raw.gitmirror.com`（镜像）

哪个先答上来，就用哪个下载 `kernel.bin`（路径前缀一致，所以内核也走同一个源）。
每条都会打印尝试过程，全挂时给一句 `update: no mirror answered.`。

实测：在某网络下 1、2、3 都被掐，第 4 个 `gh-proxy.com` 握手成功，
读到 `remote v1.9.1, local v1.9.2` 并正确判定已是最新。
手动指定源也照旧可用：`update https://cdn.jsdelivr.net/gh/ceshidarui/MiniOS-Update@main/update.txt`

## 15. Windows CMD 风格批处理（v2.1 起，v2.2 补齐）

v2.1 把 `.bat` 从“逐行丢给 shell 分发器”重写成一个真正的批处理解释器，v2.2 又补上了
管道、连接符、括号块、`for /f`、延迟扩展和路径修饰符：
脚本先读入内存、拆行、预扫描标签，再按行执行，支持跳转、变量、条件、循环和嵌套调用。
C: 盘预置了 `WINBAT.BAT`（综合演示/自测）、`WINSUB.BAT`（被 call 的子脚本）、
`EOFTEST.BAT`（`goto :eof` 测试），开机后直接输入：

```
winbat.bat alpha beta gamma
```

### 15.1 已支持的语法（Windows CMD 常用子集）

| 类别 | 语法 |
| --- | --- |
| 注释/回显 | `REM ...`、`:: ...`、行首 `@` 抑制回显、`@echo off/on`、`echo.` 空行、`pause` |
| 标签/跳转 | `:label`、`goto label`、`goto :eof`（结束当前脚本） |
| 变量 | `set VAR=value`、`set VAR=` 删除、`set` 列出全部、`%VAR%` 展开 |
| 内置变量 | `%CD%`（含盘符，根目录为 `C:/`）、`%RANDOM%`、`%ERRORLEVEL%` |
| 参数 | `%0..%9`、`%*`（`%0` 保留调用时的原样写法）、`shift`（只移动 `%1..%9`，不动 `%0`） |
| 条件 | `if [not] exist <文件或目录>`、`if [not] defined <变量>`、`if [not] errorlevel N`（≥N 为真）、`if [not] "<a>"=="<b>"`（大小写不敏感），可嵌套 |
| 循环 | `for %%i in (a b c) do ...`、`for %%f in (*.TXT) do ...`（`*`/`?` 通配）、`for /l %%i in (起,步,止) do ...`（支持负步长）、`for /d %%d in (*) do ...`（只枚举目录） |
| 调用/退出 | `call file.bat arg1 arg2`（最多 3 层嵌套，参数与变量在返回后恢复）、`exit /b N`（结束当前脚本并把 N 交给调用者的 `%ERRORLEVEL%`） |
| 连接符 | `cmd1 & cmd2`（都执行）、`cmd1 && cmd2`（左边成功才执行）、`cmd1 || cmd2`（左边失败才执行），严格从左到右，可混用如 `A && B || C` |
| 管道 | `命令1 \| 命令2`，配合内置过滤器 `find`（`/i /v /c /n`）、`findstr`、`sort`（`/r`）、`more`；也支持 `find <文本> 文件` |
| 代码块 | `if ... ( ... ) else ( ... )`、`for ... do ( ... )` 的**多行**括号块，块内按行执行 |
| 算术/输入 | `set /a 表达式`（`+ - * / %`、括号、`0x` 十六进制、变量名、`,`/`;` 连续赋值、裸表达式打印）、`set /p 变量=提示` |
| 延迟扩展 | `setlocal EnableDelayedExpansion` / `DisableDelayedExpansion` / `endlocal`，`!VAR!` 在执行时取值（可写 `set /a N=!N!+1` 累加） |
| 路径修饰 | `%~0`、`%~1`、`%~f0`、`%~d0`、`%~p0`、`%~n0`、`%~x0`、`%~dp0`、`%~nx0` 等组合 |
| 命令 | 脚本里的普通行仍走全部内置命令（`dir`/`cd`/`md`/`rd`/`del`/`ren`/`type`/`copy`/`edit` 等） |

> 说明：`for` 变量在脚本里写双百分号 `%%i`，在交互命令行直接写单百分号 `%i`。
> 交互模式下也能直接用 `set X=hello` 然后 `echo %X%`。

### 15.2 暂不支持（诚实边界，不是“100% 兼容 CMD”）

v2.2 之后剩下的差距只有两类，都属于“裸机做不到”而不是“懒得写”：

- **调用外部程序**：没有 PE 加载器，`for /f ... in ('某exe')`、`\| more.exe` 这类真实
  Win32 程序都跑不了；过滤器是内核自带的实现，行为覆盖常用开关但不是逐字节复刻。
- **`cmd.exe` 的进程语义**：`setlocal` 的变量栈只有一层嵌套语义、`%DATE%`/`%TIME%`
  等依赖 RTC 的变量、`>nul` 之外的通用重定向（`2>&1`、`< 文件`）都还没有。

另外这些细节也和 CMD 不完全一致：

- 引号内含空格的单个参数（`call "a b.bat"`）仍会被空格拆开；
- `if /i` 不需要写（字符串比较默认大小写不敏感）；
- 脚本内裸 `exit` 只结束当前脚本，不关机；关机用交互命令 `exit`（走 ACPI S5）。
- `for /f "usebackq"` 已支持：`"文件"` 读文件、`'文本'` 当字符串、`` `命令` `` 取输出；
  不加 `usebackq` 时按 CMD 规则 `"文本"` 是字符串、`'命令'` 取输出。

### 15.3 无头自测

`tools/qemu_bat_test.py` 会启动 QEMU（无网卡），通过 QMP 注入键盘运行
`WINBAT.BAT` / `EOFTEST.BAT`，抓取串口日志并对 47 项结果逐条断言：

```
python3 tools/qemu_bat_test.py build/mini-os.raw
python3 tools/qemu_bat22_test.py build/mini-os.raw   # v2.2 新语法
```

`qemu_bat22_test.py` 会临时往 C 盘塞一个 `V22.BAT`（不动发布镜像），断言 20 项：
`set /a`、`!VAR!`、`%~dp0`、管道 + `find`/`sort`、`for /f`、`&&`/`||`、`if else`、
多行括号块、失败后的 `if errorlevel`，以及提示符下的管道与连接符。

> 注意：项目目录若位于网络/特殊文件系统（如 `hpvs_fs`），QEMU 的 fcntl 写锁会误报
> “image is busy”。脚本会自动把镜像复制到本地 `/tmp` 再启动。

## 16. 直链下载 wget（v2.3）

```
wget <链接> [保存位置]
download <链接> [保存位置]        (同一条命令)
```

- 链接写 `https://...` 或 `http://...`；不写协议默认按 https 处理。
- 保存位置可以省略（用链接里最后一段当文件名），也可以带盘符和子目录：
  `wget https://host/a.bin D:\SUB\A.BIN`
- 边下边写盘（512 字节一段直接落盘），不占内存；失败会删掉半截文件，最多从头重试 3 次。
- 支持 3xx 跳转（http 跳到 https 也认）、`Content-Length` 和 chunked 传输。
- 已验证：GitHub raw 下 128 字节和 10 KB 文件、子目录、D: 盘、404 不留残留文件、301 跳转。

这一版顺带修了 TCP 的一个老 bug：接收缓冲写满后从不补发窗口通告，对端一旦收到零窗口就再也不发数据，表现为「下到 8 KB 左右卡住、20 秒后超时」。现在每读走一段就立刻 ACK 新的窗口。

## 17. 看图：img 命令（v2.4）

```
img DEMO.BMP
view DEMO.BMP        (同一条命令)
```

- 把屏幕切到 **1024×768×32 位真彩色** 的线性帧缓冲，用最近邻采样把 BMP 等比缩放居中显示，按任意键回到文本模式（原来的屏幕内容会原样恢复）。
- 不需要 BIOS、不进实模式：用的是 Bochs/QEMU VBE 扩展寄存器（I/O 端口 0x1CE/0x1CF），帧缓冲地址从 PCI 配置空间里 VGA 设备的 BAR0 读出来，切模式就是几个 out 指令。
- 支持未压缩的 24 位 / 32 位 BMP，自底向上和自顶向下（负高度）都认，行按 4 字节对齐，文件按 4 KB 窗口流式读取，不会整个读进内存。
- 回文本模式时重新编程 80×25 文本模式的寄存器组，再把备份的 4 KB 文本缓冲区写回 0xB8000，光标位置一并恢复。
- 已验证：QEMU `-vga std` 下切 1024×768、四象限颜色正确、按键后回到 720×400 文本模式；会给一张 1024×768 的截图。
- 注意：这个接口是 Bochs/QEMU 的扩展。没有它的机器（例如某些虚拟化平台自带的模拟显卡）上 `img` 会提示不支持。

## 18. 中文输入法与字形修复（v2.5 起，v3.0-dev 换成拼音）

### 18.1 为什么"中"字看起来裂开了

排查结论是**字库本身没问题**：`HZK16` 是标准的 32 字节平面点阵，
前 16 字节左半字、后 16 字节右半字，和 `ime_hzk_glyph()` 的读取方式一致。
真正的原因是 VGA 文本模式的 **9-dot 字符格**：80×25 模式默认每格 9 个像素，
即 8 像素字形加 1 列强制间距，汉字占两格，中间那道 1 像素缝永远空白，
正好把"中"的中竖切断；"人""王"没跨中缝，所以看不出来。

修法是在中文模式打开时把序列寄存器 SR01 的 bit0 置 1，切到 8-dot：

```c
outb(0x3C4, 0x01);
outb(0x3C5, inb(0x3C5) | 0x01);
```

切回英文时清掉这一位。代价有两个：中文模式屏幕物理分辨率从 720×400 变成
640×400，ASCII 字符间距变紧。字形本身一个字节都没动。

### 18.2 拼音输入法（v3.0-dev）

- `pinyin on|off`（别名 `py`）开关，`Ctrl+Space` 切换中英文，候选栏画在屏幕最底行。
- 数据文件 `PINYIN.DAT`，85 KB：400 个无声调音节、6763 个汉字、约 2900 个双字词。
  格式是 `PYN2` + 三个 `u16` 计数（音节 / 字 / 词），音节记录 12 字节
  （8 字节拼音 + 起始下标 + 字数），字表每字 3 字节 UTF-8，词表 20 字节
  （14 字节拼音 + 6 字节汉字）。拼音和字表必须存 UTF-8 而不是 GB 码，
  因为整条显示链路（`vga_putc` → `lang_hanzi_slot` → `ime_hzk_glyph`）吃的就是 UTF-8。
- 查找分三级，前一级没结果才走下一级：
  1. **词表精确二分** —— `nihao` 直接命中"你好"；
  2. **单字前缀匹配** —— 遍历 400 个音节，`ni` 拿到你泥尼拟逆腻妮霓…；
  3. **音节拆分** —— 前两级都空时，把缓冲区切成两段或三段音节，各取头几个字组合：
     两段各取前 3 字（最多 9 个候选），三段各取前 2 字（最多 8 个）。
     所以 `nihao`、`xiexie`、`woaini` 就算词表里一个都没有，也照样出"你好""谢谢""我爱你"。
- 词表由 `tools/gen_pinyin_data.py` 生成：字频取 jieba 的 `dict.txt`，拼音取 pypinyin。
  **jieba 的词典是新闻语料，里面根本没有"你好""谢谢""再见"**，所以脚本里带了一份
  70 词的核心补充表，优先级压过语料词频——否则最常打的两个字反而打不出来。
- 按键：`1-8` 选字、空格提交首选、`=` 或 `]` 下一页、`-` 或 `[` 上一页、`Esc` 取消。
- 候选池 120 项、每页 8 项，池里最多放三个汉字（9 字节 + NUL）。
- 三个数据文件由 `ime_init()` 开机读入固定地址：拼音 `0x210000`、`HZK16` `0x290000`、
  `U2G.BIN` `0x2E0000`，都不占内核 `.bss`。
- IME 开着时字母进候选，敲 shell 命令前先 `Ctrl+Space` 关掉。
- 五笔已经整个删掉（`WUBI.DAT`、`wubi` 命令、帮助文案一并移除）。

## 19. 外部应用加载器与 C 库（v3.0）

v3.0 把内核第一次做成了"能跑别人程序"的系统。

- **内核搬到 1 MB 以上**。原来是 `0x10000`，`.bss` 一直卡在显存（`0xA0000`）下面，
  只剩 948 字节余量，v3.0 的新代码直接溢出。现在 MBR 先把镜像读进低内存
  `0x10000`，进保护模式后用 `rep movsd` 搬到 `0x100000` 再跳过去，
  构建时的地址检查也从"不能进显存"改成"不能进 IME 数据区"。
- **`app <文件.bin>`**：把扁平 32 位二进制装到 `0x340000`，栈顶 `0x400000`，
  上限 256 KB，通过 `int 0x80` 提供 15 个系统调用，退出后自动还原文本模式。
- **`cc` 支持 `#include "LIB.H"`**：库文件从当前 FAT12 目录读，最多三层嵌套。
- 内存需求从 1 MB 提到 **4 MB 以上**（Hyper-V 默认配置就够）。

完整的系统调用表、汇编和 C 两种写法的模板、常见崩溃对照表，见
[`docs/app-dev-guide.md`](docs/app-dev-guide.md)。

C 盘预置三个示例应用（源码在 `tools/apps/`）：

| 文件 | 演示内容 |
|---|---|
| `HELLO.BIN` | ping、读 `HELLO.TXT` 回显、写 `OUT.TXT` |
| `INFO.BIN` | `size` 系统调用 + 十进制打印 |
| `GFX.BIN` | 切 640×480 画条纹，2.5 秒后切回文本 |

`tools/qemu_app_test.py` 自动验证：目录列表、三个应用、`type OUT.TXT` 回读、
`cc USEH.C` 走 include、`cc HELLO.C` 无回归，全部通过。

### 19.1 声音播放器与文件转换器（都在应用里，内核没加一行相关代码）

这两个功能是照"不要塞进内核"的要求做的：内核只多了一个通用能力——把命令行
参数传给应用（`app CONV.BIN IMG A.PNG B.BMP` 里的 `IMG`、`A.PNG`、`B.BMP`，
系统调用 `0x0F argc` / `0x10 argv(i)`）。播放和编解码全部是 `tools/apps/` 下的
C 代码，跑在 ring 0 的扁平二进制里，直接摸硬件端口。

**`SOUND.BIN` — PC speaker 播放器**

```bat
app SOUND.BIN               播放内置示例（小星星）
app SOUND.BIN STAR.TON      播放指定乐谱
```

用 8253 通道 2 产生方波、`0x61` 端口开门放音，节拍靠内核的 `sleep` 系统调用。
乐谱是纯文本 `.TON` 格式（8.3 文件名只能三字母扩展名）：

```
tempo 120          ; 每分钟拍数，一拍 = 60000/tempo 毫秒
octave 4           ; 后续音符的默认八度
C 1                ; 音名 + 拍数，支持 0.25 / 0.5 / 1.5
D# 0.5             ; 升号；Bb 降号也认
C5 1               ; 也可以直接写八度
R 1                ; 休止
A4 250ms           ; 直接给毫秒
```

C 盘预置 `STAR.TON`（小星星）和 `ODE.TON`（欢乐颂开头）。

**`CONV.BIN` — 文件转换器**

```bat
app CONV.BIN IMG  IN.PNG  OUT.BMP    图片 → 24 位 BMP
app CONV.BIN AUD  IN.WAV  OUT.TON    音频 → .TON 乐谱
app CONV.BIN INFO FILE               只看签名和格式
```

| 类别 | 真的能读的 | 明确不支持的 |
|---|---|---|
| 图片 | PNG（8 位，非隔行，灰度/RGB/调色板/带 alpha）、BMP（24/32 位未压缩）、PPM P6/P3、PGM P5、TGA（2/3/10/11） | JPEG、GIF、16 位或 1/2/4 位 PNG、隔行 PNG、RLE 压缩的 BMP |
| 音频 | RIFF/WAVE，PCM 8 或 16 位，单声道或立体声 | MP3、AAC、OGG、FLAC |

PNG 那边是自己写的 inflate（stored / 固定 Huffman / 动态 Huffman 三种块都支持）
加五种行滤波还原，没有借助任何外部库。音频那边把波形降采样到 8 kHz、每 40 ms
用自相关估基频，再把频率对到最近的半音，输出带毫秒时长的乐谱——所以是一条
闭环：`WAV → .TON → SOUND.BIN 放出来`。

输出的 BMP 一律 24 位、行序跟随源文件（top-down 就写负高度），这样 `img` 命令
能直接看，大图也不需要整幅缓存在内存里。

**这两个功能在真机上的边界（重要，别当成坏了）**

- PC speaker 是老式主板上的小喇叭，Hyper-V 的第 1 代虚拟机**默认不模拟它**，
  在 Hyper-V 里大概率是静音（命令照跑、`Done:` 照打印，就是听不见）。
  QEMU 可以：`-audiodev wav,id=snd,path=rec.wav -machine pcspk-audiodev=snd`
  能在宿主机录到波形，本项目就是用这个验证的（非零样本占比 100%、峰值 24831）。
- 转换器受 FAT12 8.3 文件名约束，输出名不能超过 `XXXXXXXX.XXX`。

`tools/test_v30_conv.py` 是全自动验证：10 项断言（文件在盘、用法、WAV→TON、
乐谱内容、PNG→BMP、BMP 识别、BMP 上屏、两个播放路径、录音有声）全部 PASS。

### 19.2 在 MiniOS 里和豆包网页版聊天（`ai` 命令）

内核自己发 HTTPS POST，直接打豆包网页版的对话接口，把回答打在字符终端上。
全程没有浏览器、没有本地代理、没有 Node/Python 之类的中间层——就是
TLS 客户端 + HTTP POST + SSE 解析。

**怎么用**

```
ai                                    显示用法
ai key <sessionid>                    保存登录 Cookie 到 C:\AI.CFG
ai status                             看有没有存过
ai clear                              删掉 Cookie
ai end                                结束上下文，并把这条对话从账号里删掉
ai end force                          只清本地记录，不动服务端
ai ctx                                看当前会话 id 和已用轮数
ai 今天天气怎么样                       发一条，回复打屏
ai selftest                           离线自检：不联网验证解析和中文显示
```

`sessionid` 从浏览器拿：登录 doubao.com → F12 → Application → Cookies →
复制 `sessionid` 的值（一长串 32 位十六进制）。它属于登录凭证，会过期，
过期了重新复制一次就行。**注意 `ai` 的消息受 shell 行宽限制，一次大约 75 个汉字**
（命令缓冲 256 字节，UTF-8 一个汉字 3 字节）。

**协议长什么样**（逆向自网页端，已实测）

```
POST /chat/completion?aid=…&device_id=…&fp=…   HTTP/1.1
Host: www.doubao.com
Accept: text/event-stream
Content-Type: application/json
Cookie: sessionid=…

{"client_meta":{…,"bot_id":"7338286299411103781",…},
 "messages":[{"content_block":[{"block_type":10000,
    "content":{"text_block":{"text":"你好"}}}]}],
 "option":{…,"need_deep_think":0,…},
 "ext":{"use_deep_think":"0","fp":"…"}}
```

回答是 SSE：每行 `data: {…}`，增量文本在 `"text"` 字段里，`\uXXXX` 转义解成
UTF-8 后交给 VGA 的汉字渲染（16x16 点阵，字模从 `HZK16` 现取现装）。
错误响应不是 SSE 而是普通 JSON，`code` 会被翻译成人话：

| code | 屏幕上说 |
|---|---|
| 710012001 | 登录失效——sessionid 不对或已过期 |
| 710022002 | 请求被风控拦下（msToken） |
| 710022004 | 豆包要求人机验证，去浏览器过一下滑块 |

**已验证到什么程度（诚实说明）**

`tools/test_v30_ai.py` 在 QEMU 里跑 8 项断言，全部 PASS：

1. 用法文本
2. 离线重放一段内置 SSE，解析器吐出中文
3. `\uXXXX` 转义正确还原
4. `ai key` 写入 AI.CFG
5. `ai status` 读回
6. `dir` 里能看到 AI.CFG
7. 真的和 www.doubao.com 完成 TLS 握手
8. 服务端把假 Cookie 判成 `710012001 login invalid`——说明请求体、头部、
   路由全部被正确解析

**真实账号实测（已通过）**：用一个有效的 sessionid 在 QEMU 里跑 `ai say hello
in one short sentence`，屏幕上是：

```
ai：服务器 IP 117.149.250.101
ai：正在连接 www.doubao.com……
ai：正在思考……
----- 豆包 -----
Hello!
------------------
```

整条链路成立：TLS 握手 → POST → SSE → 解析 → 显示。

**一个踩过的坑**：豆包会在 SSE 里先把你自己的问题原文回显一遍，于是屏幕上会出现
`say hello in one short sentenceHello!` 这种粘在一起的怪样子。现在第一个事件会被
暂存在内存里，如果它和用户输入完全相同就直接丢掉，只有真正的新内容才上屏。

### 19.3 多轮上下文和"结束上下文"

早先的结论是"服务端不认 `client_meta` 续接、每句都是独立的"，**那是错的**——
当时的请求没把 `section_id` 和 `query_list[].message_index` 一起带上。补齐之后
同一个 `conversation_id` 能一直续下去，豆包真的记得前面说过的话。

`ai <文字>` 第一次发话时，内核从 SSE 的 `SSE_ACK.ack_client_meta` 里取出
`conversation_id` / `section_id` / `message_index`，连同已用轮数写进 `C:\AI.SES`
（格式 `conv|sec|index|turns`）。之后每句话都在这个会话里接着聊。

- 上限自定 **20 轮**，每轮结束打印 `[第 N/20 轮，上下文保留]`，满了拒绝并提示先 `ai end`。
- `ai ctx` 只读不联网，报告会话 id 和已用轮数。
- `ai end` 先发 `POST /samantha/thread/delete`（body `{"thread_id":"<conv>"}`），
  服务端回 `code:0` 才算删掉，然后才抹掉本地记录——这条对话会从你豆包账号的
  侧边栏里消失，不会堆到上限。
- 删失败（连不上或没确认）**不清**本地记录，只提示重试或 `ai end force`，
  避免出现"本地忘了、服务端还挂着一条"的孤儿会话。
- 所有请求都会重新解析域名并最多重试 3 次：边缘节点偶尔会把 TLS 握手吞掉，
  换一个 IP 再打通常就通了。

实测（QEMU + 真实 sessionid）：第一轮 `ai my name is bill, please remember it`，
第二轮 `ai what is my name answer with the name only` → `Bill`，`ai ctx` 显示
`2 / 20`，`ai end` 返回"已删除"，再 `ai ctx` 变成"当前没有上下文"。

**还没验证的边界**：一次消息最多约 75 个汉字（shell 行缓冲 256 字节）；回复超过
24 KiB 会被截断；`sessionid` 过期后要手动重换（内核里没有浏览器，无法自动续期）。

**中文字符中间那条竖缝**：VGA 文本模式默认是每字符格 9 个点（dot clock），
而我们的字模是 8 像素宽，多出来的那一列就是空白。一个汉字占两格，中间和两侧
各多一列，看起来就像字被竖着切开、中间空了一条一像素的线。现在 `vga_init()`
把 Sequencer 的 Clocking Mode（0x3C4/0x01）写成 `0x01`，也就是 8 点一字符格，
图形模式切回文本时（`gfx.c` 的 `vga_text_registers()`）也用同一个值。
注意：QEMU 内部本来就按 8 像素渲染，这处改动在 QEMU 截图里看不出差别，
要在真实 VGA 环境（如 Hyper-V 直通显卡）上才看得出来。

**顺带修掉的一个真实 bug**：为了给 `ai` 腾出静态缓冲，内核可用空间上移到
0x210000；一挪就把 `U2G.BIN`（UTF-8→GB2312 索引表）放到了 `WUBI.DAT` 的同一个
地址上，34 万字节的五笔词库把整张表覆盖掉（v3.0-dev 起五笔已换成 85 KB 的拼音表，这个坑也一并没了）——表现是终端里一部分常用汉字变成
`?`，因为查不到码位就退回内核内置的几十个 UI 字模。现在 U2G 放在 HZK16 之后的
0x2E0000，注释里写清了为什么不能放在 0x210000~0x290000 之间。

## 20. C 解释器加 double 和变长数组（3.0 开发版）

v1.8 起 `cc` 只认 `int`，原因写在当年那句注释里：每个值就是一个 32 位整数，
变量表是"名字 → 一个 int 槽"。这套东西跑不了小数，也跑不了数组——数组要求
"名字 + 下标"能定位到一个可读可写的格子，等于要在解释器里引入左值和寻址。
当时内核还卡在显存下方、只剩 948 字节余量，所以砍掉了。v3.0 把内核搬到 1 MB
以上之后，这些地方就不再是问题了。

### 20.1 值变成带类型的三态

`Num` = 一个 `double` 加一个 `kind`（`0` 整数 / `1` 浮点 / `2` 字符串）。
整数也放在 `double` 里，2^53 以内精确，`int` 的 2^32 全范围不会丢精度。
字符串靠 `kind` 区分，所以 `printf("%s", x)` 仍然可用。

算术按 C 的规则提升：任一边是浮点就走浮点；两边都是整数时 `/` 仍然整除、
`%` 和位运算仍然要求整数。把浮点存进 `int` 变量会被截断（`int n = 3.99` → `3`），
`%d` 打印浮点也是截断。

### 20.2 数组

- 语法：`int a[10];`、`double d[4];`、`int a[n];`、`int a[n + 1];`、`int a[b[2]];`
  ——长度可以是任意整数表达式，**执行到这条声明语句时才求值**（C99 的变长数组）。
- 元素存一个共享池（4096 格），函数的数组在声明语句执行时从栈顶切一块，
  函数返回时整块归还，所以递归不会漏；同一帧里第二次执行同一条声明（循环体）
  会把上一轮那块还给栈顶再重新切。
- 支持下标读写、嵌套下标、`a[i]++`、`a[i] += 3` 这类左值操作。
- 越界会被拦住：`array index out of range`，不会踩坏别的东西。
- 初始化列表见 §21.5；数组名不带下标时退化为指向首元素的指针（见 §21.1）。

### 20.3 浮点格式输出

`%f` 默认 6 位小数，支持 `%.Nf`（N 为 0～9）和 `%8.2f` 宽度。
打印前做四舍五入，`%.4f` 的 2.928968 输出 `2.9290`。
超过 1e15 打印 `inf`，NaN 打印 `nan`。

### 20.4 已验证

`DOUBLE.C`、`ARRAY.C`、`EDGE.C` 三个新示例随镜像预置，跑出来的结果：

```
a=1.500000 b=2.250000 c=4.375000
7.0/2.0 = 3.500000
7/2 = 3
mix 1+2.5*2 = 6.000000
harmonic(10) = 2.9290
2^10 = 1024.000000
compare: 1.5000 < 4.3750 -> 1
---
sum of squares 0..9 = 285
a[3] = 9, a[9] = 81
double array sum = 12.000000
sorted: 1 2 3 5 7 9
---
1/3 = 0, 1.0/3 = 0.333333
int n = 3.99 -> 3
2
cc: runtime error: array index out of range (line 25)
```

`cc HELLO.C` 与 `cc USEH.C`（含 `#include`）回归通过：fib 数列、
1..100 求和、`MYLIB.H` 的 square/triple 全部保持原值。

### 20.5 变长数组

`VLA.C` 与 `VLAREC.C` 两个示例：

```
n=6 sum=55
b = 10 11 12 15
d[3]=1.500000 d[5]=2.500000
pass 1 len 2 last 1
pass 2 len 4 last 3
pass 3 len 6 last 5
done
---
bottom k=1 buf[0]=100
walk(4)=1006
```

长度算错的情况会被拦住，不会踩内存：

```
int n = 0; int a[n];              -> array size out of range (1..4096)
int a[3000]; int b[3000];         -> out of array space
```

`VLAREC.C` 的看点：每层递归各自按自己的 `k` 切一块 `buf`，返回时整块回收，
所以 `walk(4)` 用到的四块内存在同一时刻都是活的，互不覆盖。

---

## 21. 指针、结构体、malloc、多维数组（同一版续）

上一节里数组还是"特殊语法"，这一版把值模型彻底换成**静态类型 + 线性内存**，
于是指针、结构体、动态内存一起进来了。

### 21.1 为什么必须先有内存

老模型里变量就是"一个槽里放一个 `Num`"，`&x` 根本无从谈起。
新模型给解释器划了一块 128 KB 的 `cc_mem`：

| 区间 | 用途 |
|---|---|
| `0 .. 32KB` | 静态区（全局变量、字符串字面量），地址 0 保留作 `NULL` |
| `32KB .. 64KB` | 栈区，函数帧的局部变量和数组 |
| `64KB .. 128KB` | 堆区，`malloc` 在这里切 |

变量表变成"名字 → 类型 + 地址"，变量本身住在 `cc_mem` 里，
所以取地址、指针解引用、结构体整体拷贝都能落地。

### 21.2 静态类型

每个表达式节点在解析期就带上 `Type`：

`kind`（`int` / `double` / `pointer` / `struct` / `void`）+ `dims[3]`（数组维度）+
`sid`（结构体编号）+ `pkind` / `pdims` / `psid`（指向什么东西）。

解析期算类型，运行期只搬字节——`sizeof` 能在解析期就给出结果，
`p + n` 也知道该乘几。

### 21.3 指针

```c
int x = 41;
int *p = &x;
*p = *p + 1;
int q[4];
q[2] = 20;
printf("%d %d\n", *(q + 3), q[2]);
```

- `&` 生成取地址节点，`*` 生成解引用节点，`p + n` 按 `ptr_step`（元素大小）缩放
- 数组名出现在表达式里时退化成"指向首元素的指针"
- 指针比较按地址整数比；`p == 0` 就是判空
- 解引用 0 会中断执行并报 `cc: runtime error: dereference of a null pointer (line N)`，
  内核不受影响

### 21.4 结构体

```c
struct point { int x; int y; };
struct box { struct point lo; struct point hi; };

struct point p;
p.x = 3;
struct box *b = malloc(sizeof(struct box));
b->hi.y = 40;      /* 解析期改写成 (*b).hi.y */
```

- 定义结构体时算好每个字段的偏移，字段最多 12 个，同时存在最多 8 个结构体
- 支持嵌套、结构体指针、`->`、结构体整体赋值（按字节拷贝）
- `sizeof(struct point)` 得 8，`sizeof(struct box)` 得 16
- 结构体数组、结构体指针下标（`p[2].x`、`(p + 1)->y`）都能用

### 21.5 多维数组与初始化列表

```c
int m[3][4];
m[2][3] = 23;
sizeof(m);                       /* 48 */

int a[5] = {1, 2, 3};            /* 后两个是 0 */
int g[3][3] = {{1,2,3},{4,5,6}};
struct point q = {3, 4};
```

- 维度最多三维，每一层下标单独查越界
- 初始化列表按嵌套花括号递归摊平，再逐个写进内存，没写到的补 0

### 21.6 堆

`malloc(n)` / `free(p)` 是真正的首次适配分配器：

- 每块前面 8 字节块头：`size` + `used`
- 空闲块够大就切一刀，剩下的继续挂在空闲链上
- `free` 之后和相邻空闲块合并，反复 malloc/free 不会把堆啃碎
- 堆只有 64 KB，超了报错而不是返回野指针

### 21.7 已验证

新增六个示例全部随镜像预置，串口原文：

```
cc PTR.C
x=41 *p=41
after *p=x+1: x=42
q[2]=20 *(q+3)=30
after q=q+4: *q=40
dp[1]=2.500000 d[1]=2.500000
null pointer equals 0
sizeof(int *) = 4
---
cc STRUCT.C
p = (3, 4)
after q=p and q.x=10: p.x=3 q.x=10
box area = 28
pp->y=40 p.y=40
sizeof(struct point)=8 sizeof(struct box)=16
---
cc MATRIX.C
m[0][0]=0 m[2][3]=23
sum=138
row[2]=12
grid[0][0]=1.500000 grid[1][1]=2.500000
sizeof(m)=48
---
cc INIT.C
g = 7 8 9
a = 1 2 3 0 0
d[1]=2.500000
m[0][2]=3 m[1][2]=6
---
cc HEAP.C
p[4]=16 p[9]=81
q = 100 200 300
after free+malloc: 7 .. 11
d[2]=3.250000
sizeof(double)=8
heap still works: 42
---
cc SARR.C
a[0].y=0 a[1].y=10 a[2].y=20
p[2].x=2 (p+1)->y=10
sizeof(a)=24 sizeof(struct pt)=8
```

`HELLO.C`、`USEH.C`、`DOUBLE.C`、`ARRAY.C`、`VLA.C`、`VLAREC.C`、`EDGE.C`
回归全部通过，输出与上一版逐字一致。

### 21.8 还不支持

`char` 仍按 4 字节 int 处理；没有 `<stdio.h>` 这类标准头，`printf` 是解释器内置的。
`typedef`、数学函数、`%p` 见 §23。

---

## 22. 多级指针与结构体返回值

上一节收尾时还留着两个洞：`int **` 被直接拒绝，函数不能返回结构体。
这两处都补上了。

### 22.1 指针层数变成数字

`Type` 里多了一个 `star` 字段，记的是层数：`int *` 是 1，`int **` 是 2，
`int ***` 是 3。取地址就是层数加一，解引用就是层数减一；
被指向的"最终类型"还是那套 `pkind / psid / pdims`，所以
`struct point **` 也能正常解析，步长按 4 字节算（指针本身的大小）。

```c
int x = 7;
int *p = &x;
int **pp = &p;
int ***ppp = &pp;
printf("%d %d %d %d\n", x, *p, **pp, ***ppp);

**pp = 42;              /* 直接改 x */
int *q = *pp;           /* 取回一级指针 */
int *tbl[2];            /* 指针数组：类型是"指针 + 一维" */
tbl[0] = &a;
tbl[1] = &b;
printf("%d\n", *tbl[1]);
```

`sizeof(int *)` 和 `sizeof(int **)` 都是 4，`pp == &p` 得 1。

### 22.2 结构体返回值

函数声明前面的类型现在会被记住（`Function.ret_type`），`return` 一个结构体变量时，
值是一个"结构体 + 地址"。难点在于被调函数的栈帧马上就没了，
所以返回的那一刻会把结构体按字节复制到一个专门的返回区：

- 返回区在静态区顶端，32 KB 处往上留了 4 个 128 字节的槽轮转使用
- 栈区从 32 KB 开始增长，两边不重叠
- 调用方拿到的地址是返回区的地址，`mem_store` 照常整块复制到目标变量

```c
struct point { int x; int y; };
struct point make(int x, int y) { struct point p; p.x = x; p.y = y; return p; }
struct point swap(struct point v) { struct point r; r.x = v.y; r.y = v.x; return r; }

struct point a = make(3, 4);      /* 声明时直接初始化 */
struct point b;
b = make(7, 8);                   /* 赋值 */
printf("%d\n", make(5, 6).x);     /* 对着临时对象取成员 */
struct point c = swap(b);         /* 结构体还能当参数传 */
```

解析期会登记每个函数的返回类型，所以 `make(5, 6).x` 这种写法不需要额外声明。

### 22.3 已验证

```
cc PTR2.C
x=7 *p=7 **pp=7 ***ppp=7
after **pp=42: x=42
through *pp: x=43
array of pointers: 10 20
sizeof(int*)=4 sizeof(int**)=4
pp == &p: 1
---
cc RETS.C
p = (3, 4)
q = (7, 8)
direct: 5 6
after swap(q): (8, 7)
q untouched: (7, 8)
```

`q untouched: (7, 8)` 这一行是重点：`swap(q)` 是传值，原结构体没被改。

---

## 23. typedef、数学库与 %p

### 23.1 typedef 类型别名

别名表最多 24 个，支持三种常见写法：

```c
typedef int MyInt;                 /* 基本类型 */
typedef int *PInt;                 /* 指针 */
typedef struct point { int x; int y; } Point;   /* 结构体，可同时定义 */
typedef struct { int x; int y; } Pair;          /* 匿名结构体 */
```

- 顶层和函数体内都能写 `typedef`
- 别名后面还能继续加 `*`：`PInt *pp` 等价于 `int **pp`
- `typedef struct point { ... } Point;` 会同时登记结构体标签和别名，
  之后 `struct point` 和 `Point` 都能用

### 23.2 内置数学函数（MATH.H）

`#include "MATH.H"` 之后直接调用，不需要任何声明——函数是解释器内置的，
MATH.H 里只有说明注释（写函数声明反而会被当成函数定义报错）。

| 函数 | 说明 |
|---|---|
| `sqrt(x)` | 平方根，牛顿迭代 |
| `pow(x, y)` | 整数指数走连乘；小数指数走 `exp(y*log(x))` |
| `fabs(x)` | 浮点绝对值 |
| `floor(x)` / `ceil(x)` | 向下 / 向上取整 |
| `exp(x)` / `log(x)` | 指数 / 自然对数（级数） |
| `sin(x)` / `cos(x)` | 三角函数（泰勒级数，参数自动归一化到 [-π, π]） |
| `abs(i)` | 整数绝对值 |

这些函数全部用纯 C 写在 `cc.c` 里，内核不链接 libm。

### 23.3 %p 指针格式

`printf("%p", p)` 输出 `0x` 加 8 位十六进制地址，不足补零：

```
p=0x00008000 pp=0x00008004 x=1
```

### 23.4 已验证

```
cc TYPEDEF.C
a=42 *p=42 qsum=7
r=2.50
---
cc MATH.C
sqrt(2)=1.414214
sqrt(144)=12.0
pow(2,10)=1024.
pow(2.5,2)=6.25
floor(3.7)=3. ceil(3.2)=4.
fabs(-4.5)=4.5 abs(-9)=9
sin(0)=0.0000 cos(0)=1.0000
sin(pi/2)=1.0000 cos(pi)=-1.0000
---
cc PTRFMT.C
p=0x00008000 pp=0x00008004 x=1
```

## 24. 枚举、共用体、位域与函数指针

### 24.1 enum 枚举常量

顶层和函数体内都能定义，常量自动从 0 递增，也可以用 `=` 指定初值，
指定后下一个常量从该值继续递增：

```c
enum color { RED, GREEN, BLUE };          /* 0,1,2 */
enum mode  { OFF = 0, ON = 10, AUTO };    /* 0,10,11 */
```

枚举常量在表达式里就是普通 `int`，可以直接参与比较和运算。

### 24.2 union 共用体

所有字段共用同一块存储，`sizeof` 取最大字段的大小；初始化列表只填
第一个字段，后面的字段会覆盖前面的字节：

```c
union data { int i; double d; char c; };
union data u;
u.i = 0x41424344;   /* 4 字节整数 */
u.d = 3.5;          /* 同一位置改放 double */
u.c = 65;           /* 只覆盖最低字节 */
```

### 24.3 位域（bit fields）

`int a : 3;` 把字段打包进 4 字节存储单元，多个小字段共享一个单元；
当前单元放不下时自动开新单元。位域按有符号整数处理，超宽赋值会截断，
读取时按最高位符号扩展：

```c
struct flags {
    int a : 3;   /* 0..7，有符号范围 -4..3 */
    int b : 5;
    int c : 1;
    int d : 4;
};               /* 共 13 bit，sizeof(struct flags) == 4 */
```

### 24.4 函数指针

支持标准声明语法 `返回值 (*名字)(参数类型列表)`，可以先声明再赋值，
也可以在声明时直接用函数名初始化；裸函数名作为值时自动取函数入口：

```c
int add(int a, int b) { return a + b; }
int mul(int a, int b) { return a * b; }

int (*fp)(int, int);
fp = add;
fp(3, 4);                 /* 7 */
fp = mul;
fp(3, 4);                 /* 12 */
int (*fp2)(int, int) = add;
fp2(10, 20);              /* 30 */
```

同时补齐了 `int main(void)` 这种标准无参写法（`(void)` 表示没有参数）。

### 24.5 已验证

```
cc ENUM.C
RED=0 GREEN=1 BLUE=2
OFF=0 ON=10 AUTO=11
c=1
green ok
---
cc UNION.C
union size=8
i=41424344
d=3.500000
c=65 i=41
---
cc BITFIELD.C
sizeof=4
a=3 b=15 c=0 d=7
a7=-1
b31=-1
a10=2
a-1=-1
---
cc FUNCPTR.C
add(3,4)=7
mul(3,4)=12
fp2(10,20)=30
```

至此 `cc` 的类型系统已经覆盖：`int` / `double` / 多级指针 / 结构体与
共用体（含参数与返回值）/ 位域 / 枚举 / 函数指针 / 多维数组 / 初始化列表
/ `typedef` / `malloc` / 数学库。

## 25. 标准库、文件 IO、char 字节模型与编译成 bin（3.0 开发版收尾）

这一轮把"能写小算法"补成"能处理字符串、文件和字节缓冲"，并给出脱离源码
运行的字节码容器。24 个旧示例全部回归通过，新增 `FEAT / STRLIB / FILEIO /
CHAR / BINDEMO` 五个演示。

### 25.1 语言补齐

- `do { ... } while (...);`、`switch / case / default / break`
- 字符常量 `'A'`、`'\n'`、`'\0'`、`'\x41'`
- `unsigned int` 与 `%u`（无符号除法/取模）、`%o` 八进制
- 对象式宏 `#define PI 314`、`#define GREET "hi"`，预处理展开
- 数组形参 `int sum(int a[], int n)`；函数指针数组 `int (*fps[2])(int)`

### 25.2 字符串 / 内存 / 转换 / 格式化库

`strlen strcpy strncpy strcat strncat strcmp strncmp strchr`、
`memcpy memmove memset memcmp`、`atoi atof`、`rand srand`、
`sprintf snprintf`、`calloc realloc`、`isdigit isalpha isalnum toupper tolower`。

### 25.3 FAT12 文件 IO

`fopen/fclose`（`"r"/"w"/"a"`）、`fread/fwrite`、`fgets/fputs/fputc`、
`feof/ftell/fseek/rewind`，直接读写 C 盘文件，写操作即时落盘。

### 25.4 printf 格式与 char 字节模型

新增 `%u %o %e %g` 与 `l/h` 长度修饰（`%ld %lu %lx %hd`）；`%s` 同时支持
字符串字面量和 `char` 数组/指针。**`char` 现在是真正的 1 字节类型**：
`sizeof(char)==1`，`char buf[N]` 占 N 字节，下标与 `char*` 步进按字节，
`unsigned char` 零扩展、普通 `char` 符号扩展——这是文件缓冲和以后图片/字节
转换的基础。

### 25.5 编译成字节码 bin：`cc -c`

```text
cc -c BINDEMO.C BINDEMO.BIN     # 预处理 + 解析 + 序列化，打印字节数
cc BINDEMO.BIN                  # 反序列化并解释执行，不需要源码
app BINDEMO.BIN                 # 外部应用加载器按魔数分流到 cc 解释器
```

产物以 `MOSCCBIN` 魔数开头，是 **MiniOS 专用的解释器字节码容器，不是 x86
机器码、不是 Windows `.exe`，不能在 MiniOS 以外运行**；它的价值是源码编译
一次后可拷到同内核的 U 盘/磁盘脱离源码运行。真正的原生机器码后端（路 B）
仍是电脑上用 gcc/nasm 交叉编译，见 `docs/app-dev-guide.md` 第 0 节。

### 25.6 内置标准头

`#include <stdio.h>` 等尖括号头文件在磁盘缺失时由内核兜底，内置
`STDIO.H / STRING.H / STDLIB.H / CTYPE.H / STDINT.H / STDBOOL.H / LIMITS.H`，
只放宏、typedef 与常量（`NULL`、`bool/true/false`、`INT_MIN` 等），函数由
解释器按名内置分发。

## 26. 在 MiniOS 里跑 MicroPython（v3.0-dev）

上一轮讨论过"有 C 就有 Python"这个说法——不成立，因为 CPython 依赖整套 libc、
几 MB 堆和 POSIX。真正能落地的路线是 **MicroPython 移植到外部应用层**：它本来就是
为裸机写的，最小档位 ROM 只要几十 KB。

现在它是**能交互的**：敲 `app PY.BIN` 进 REPL，能读键盘、能 `import`、能读写 C 盘上的文件，
也能在任意已存在的子目录里建/读/写/删文件、用 `os.listdir` 列目录，并且支持 double
浮点（`3.14`、`%` 格式化、`inf/nan`，实测 37/37，见 26.6）。

### 26.1 怎么做的

先给内核加了一批系统调用，其余全部走 v3.0 的外部应用加载器：

1. 从 GitHub 拉 MicroPython **1.30.0**（commit `52a96d3`），以 `ports/minimal`
   为骨架新建端口目录 `../mp-port`（与 `mini-os/` 平级，不在交付包里）。
2. `src/app.c` 的 `syscall_handler` 先扩两格输入：**`0x11 getchar()`**（阻塞等一个键）
   和 **`0x12 poll_char()`**（有键返回字符，没键返回 -1）；后来为支持子目录，又加了
   **`0x13 mkdir` / `0x14 listdir` / `0x15 unlink` / `0x16 rmdir` / `0x17 stat`**
   五个目录服务，并让 `0x03/0x04/0x05` 三个文件调用先走统一的路径解析。
   ABI 表从 0x00–0x10 扩到 **0x00–0x17**。
3. 路径解析（`svc_resolve_parent` / `svc_resolve_dir`）支持 `/` 与 `\`、`.`、`..`、
   绝对/相对路径：绝对路径从 FAT 根簇 0 起，相对路径从 shell 当前目录起；中间段必须是
   已存在目录，末段不要求存在（方便新建）。
4. 用 `gcc -m32 -ffreestanding -nostdlib -mfpmath=387 -Os` 编成扁平二进制（硬件 x87 浮点，
   见 26.6），链接脚本 `../mp-port/apps.ld`，`_start` 放在 `.text._start` 从而成为镜像第一个字节。
5. `objcopy -O binary` 出约 **112 KB**（114188 字节，含 double 浮点）的 `PY.BIN`，装进 C 盘：
   - `app PY.BIN` —— 进 REPL；
   - `app PY.BIN TEST.PY` —— 跑脚本。

### 26.2 六个真实障碍，以及各自怎么绕过去

- **没有 32 位 libc 头文件**。云主机上 `libc6-dev-i386` 装不上，于是 `-nostdinc`
  加一份 12 个文件的自写头（`string.h`/`stdlib.h`/`stdio.h`/`limits.h`/`alloca.h` …），
  只放声明；实现在 `lib/string0.c`（MicroPython 自带）和我们自己的 `hal.c` 里。
- **没有 32 位 libgcc**。`-lgcc` 找不到，但去掉之后链接竟然没有缺符号——
  关闭浮点把这个依赖正好绕开了（`-mno-80387` + `MICROPY_PY_BUILTINS_FLOAT=0`）。
  这条是移植初期的历史绕法；2026-12-16 已用硬件 x87 + 静态 `libm.a`/`libgcc.a`
  把 double 浮点正式打通，见 26.6。
- **没有 stdin**。第一版只能在内存里算，因为 ABI 里只有 `write`。加 `getchar` 之后
  才接上 `mp_hal_stdin_rx_chr`，并把 `lib/readline.c` 编进来（行编辑、退格、
  上下键历史）。
- **256 KiB 上限**。最初 102 KB（打开浮点后 112 KB，见 26.6），其中 `.bss` 占 49 KB（24 KB GC 堆 + 24 KB 源码缓冲
  + 12 KB 直调 malloc 的 arena）。内核在载入 app 前会把 `0x340000` 往上 640 KB 清零，
  所以 `.bss` 是干净的，不用手写清零。
- **没有文件系统抽象，而且最初只有根目录**。`vfs_minios.c` 自己实现了一份
  `mp_vfs_proto_t`：路径规范化（补前导 `/`、`\` 转 `/`、折叠重复斜杠、转大写），
  `read`/`write`/`seek`/`close` 走 app syscall 的 `read_at`/`size`/`writer_*`，
  `stat`/`ilistdir`/`mkdir`/`remove`/`rmdir`/`import_stat` 分别接到
  0x17/0x14/0x13/0x15/0x16。内核 FAT12 驱动本来就支持目录树，缺的是把
  `/A/B/F.TXT` 解析成"父目录簇 + 末段名"这一层，`svc_resolve_parent` 补上后，
  任意已存在子目录都能读写。
- **`mp_vfs_mount` 报 `OSError: 19`（ENODEV）**。这个坑卡了一阵：`mp_vfs_mount`
  会先 `mp_load_method_maybe(obj, "mount")`，**没有 `mount` 方法就把对象当成块设备**
  送去 `mp_vfs_autodetect`，探测不到文件系统就抛 ENODEV。给 VFS 类型补一对
  `mount`/`umount` 空方法后一路打通。

### 26.3 语言能力（实测，不是宣传）

`app PY.BIN TEST.PY` 的真实输出：

```
hello from MicroPython on MiniOS
0 0 0
1 1 1
2 4 8
3 9 27
4 16 64
sum1..100 = 5050
min/max = 1 3
  name = Bill
  age = 13
fib(15) = 610
['ALPHA', 'BETA', 'GAMMA']
slice: [2, 3, 4]
enumerate: [(0, 'alpha'), (1, 'beta'), (2, 'gamma')]
zhongwen: 2 5
中文输出测试：你好，世界
done
```

也就是：`for`/`while`/`if`/递归、`dict`/`list`/推导式、切片、`enumerate`、`min`/`max`、
`sum`/`range`、异常回溯，以及**中文源码和中文输出**（字符串按字符计数，
`len("你好")==2`，因为打开了 `MICROPY_PY_BUILTINS_STR_UNICODE`）。

`app PY.BIN` 进 REPL 之后（QEMU 里实敲，不是贴日志）：

```
MicroPython 52a96d352d on 2026-12-15; minimal with unknown-cpu
>>> 1+1
2
>>> x=21*2
>>> x
42
>>> d={'a':1,'b':2}
>>> sum(d.values())
3
>>> f=open("data.txt")
>>> f.read()
'line one: hello\nline two: micro python\nline three: from disk\n'
>>> g=open("out.txt","w")
>>> g.write("written by python")
17
>>> g.close()
>>> open("out.txt").read()
'written by python'
>>> import mymod
>>> mymod.add(3,4)
7
>>> print(mymod.greet('bill'), mymod.VALUE)
hi bill 42
>>> import os
>>> os.stat('data.txt')
(32768, 0, 0, 0, 0, 0, 61, 0, 0, 0)
```

三条闭环：**键盘进得来**（REPL）、**文件读得进写出得去**（`open` 文本/二进制两种流，
文本模式返回 `str`、`rb` 模式返回 `bytes`）、**模块 import 得动**（`MYMOD.PY` 就是 C 盘上
一个普通文件，`import mymod` 走 VFS 读进来现编译）。

子目录闭环（QEMU 实敲，2026-12-16，全部 PASS）：

```
>>> import os
>>> os.mkdir("DIR1")
>>> os.mkdir("DIR1/SUB")
>>> f=open("DIR1/A.TXT","w"); f.write("hello in dir1"); f.close()
13
>>> f=open("DIR1/SUB/B.TXT","w"); f.write("deep file content"); f.close()
17
>>> os.listdir("DIR1")
['SUB', 'A.TXT']
>>> os.listdir("DIR1/SUB")
['B.TXT']
>>> open("DIR1/A.TXT").read()
'hello in dir1'
>>> os.stat("DIR1")
(16384, 0, 0, 0, 0, 0, 0, 0, 0, 0)
>>> os.stat("DIR1/A.TXT")
(32768, 0, 0, 0, 0, 0, 13, 0, 0, 0)
>>> os.remove("DIR1/A.TXT")
>>> os.listdir("DIR1")
['SUB']
>>> os.remove("DIR1/SUB/B.TXT")
>>> os.rmdir("DIR1/SUB")
>>> os.rmdir("DIR1")
>>> os.listdir("/")
['MINIOS_C', 'README.TXT', 'HELLO.TXT', 'DIR', 'HELLO.C', ..., 'PY.BIN', ...]
```

`os.stat` 第一个数是 mode：`0x4000=16384` 为目录、`0x8000=32768` 为普通文件，第 7 个数是
字节数（目录为 0）。`os.listdir("/")` 能列出 C 盘根目录全部条目，含打包脚本预置的演示目录
`DIR`（里面有 `NOTE.TXT`，内容 `This file is inside C:\DIR.`）。

预置演示目录 `DIR` 的枚举修复（2026-12-16 复测，9/9 PASS）。第一次测预置 `DIR` 时
`os.listdir("DIR")` 返回 `[]`，但 `open("DIR/NOTE.TXT").read()` 却能读到内容——按名查找
不依赖枚举，所以读得到、列不出。根因有三层，一起修掉：

1. 打包脚本 `make_fat12.py` 原来对 `.`/`..` 也走普通 8.3 规范化，把 `.` 写成 11 个空格、
   `..` 写成一个点加 10 个空格，目录项不符合 FAT 规范；`make_entry` 现在对这两个特殊名
   直接 `ljust(11)`，离线解析簇 4 得到 `b'.          '`、`b'..         '`、`NOTE    TXT`。
2. 内核 `svc_list_callback` 原来只过滤 `name[0]=='.'`，全空格的损坏项漏网，被格式化成一个
   空行；现在额外跳过主名为空格（`name[0]==' '`）的项。
3. Python 侧 `vfs_minios.c` 的 `ilistdir` 解析 `\n` 分隔结果时，遇到空行就 `break`，把后面的
   `NOTE.TXT` 全丢了；现在空行改为 `continue` 跳过、继续解析。

同时修了一个写文件的单例坑：app ABI 的写系统调用不带句柄，内核只有一个全局 writer，
原来第二个 `open("w")` 会因 `g_writer_active` 直接失败（VFS 统一报 `OSError: 5`）。
现在打开新 writer 前会先把旧的正常 flush/close，所以 `open("A","w").write(...)` 不手动
close、紧接着写 `B` 也不会丢数据；app 退出时仍未 close 的 writer 也改为保存（`close(1)`）
而不是删除（`close(0)`）。脚本以文件模式编译（`mp_compile(..., false)`），不再回显
`write()` 的返回字节数（之前屏幕上孤立的 `7` 就是 `write` 的返回值）。

干净镜像上的真实回归输出（脚本预置进镜像，QEMU 只敲 `app py.bin dirtest.py`，跑完即从
镜像移除，不进交付包）：

```
=== REGRESS BEGIN ===
1 DIR listdir: ['NOTE.TXT']
1 DIR read: This file is inside C:\DIR.
1 DIR stat: (16384, 0, 0, 0, 0, 0, 0, 0, 0, 0)
2 root has PY.BIN: True
3 T1: ['S2', 'A.TXT']
3 S2: ['B.TXT']
3 A: hello a
3 B: deep b
3 statA: (32768, 0, 0, 0, 0, 0, 7, 0, 0, 0)
4 leak1: leak1
4 leak2: leak2
4 leak3: leak3
4 cleanup: T1 removed-OK
=== REGRESS END ===
```

`leak1/2/3` 是故意不 close 连续写三个文件，验证全局 writer 自动切换、数据都落盘；
`cleanup` 验证多级目录和文件删除后能整棵清掉。

### 26.4 已知边界

- **浮点已支持**（2026-12-16 起）：double 字面量、`round/int/float/str/abs` 转换、
  `%` 取模、`%.2f/%.3f` 格式化、`**` 幂、`inf/nan`、除零异常、`1e200/1e-200` 量级均
  实测通过（QEMU 37/37 PASS），方案与排障见 26.6。`math` 模块（`sin/cos/exp/log/atan2`
  等）尚未打开——静态 `libm.a` 已链好、`math.h` 原型已补全，下一步开 `MICROPY_PY_MATH` 即可。
- **没有网络**：`socket`/`urequests` 都没编进来，联网还是得回内核用 `update`/`ai`；
  内核协议栈（网卡/TCP/HTTP/TLS/DNS）已在，缺的是 Python 侧的 socket 适配层。
- **Python 侧没有"当前工作目录"**：VFS 不实现 `chdir`，`path_normalize` 把所有路径都
  补成从 C 盘根开始的绝对路径，所以 `open("A.TXT")` 实际是 `/A.TXT`，`DIR1/A.TXT`
  等价于 `/DIR1/A.TXT`。内核 syscall 本身支持相对路径（基于 shell 当前目录）和 `.`/`..`，
  但 Python 总是传绝对路径。
- **文件名仍是 FAT12 的 8.3 限制**：主名最多 8 字符、扩展名最多 3 字符，超长直接截断，
  不生成 Windows 那种 `~1` 短名；中文文件名也按 FAT12 现有编码处理。
- **目录操作只做了单级**：`os.mkdir("A/B")` 要求 `A` 已存在（没有 `os.makedirs` 递归建）；
  `os.rmdir` 只能删空目录（非空报 `ENOTEMPTY`），`os.remove` 只能删文件（对目录报 `EISDIR`）。
- **没接 `os.rename`/跨目录移动**，也没有 `os.chdir`/`os.getcwd`；`os.listdir` 单次缓冲
  2 KB，约能放 150 个短名，目录项更多时会截断（当前 C 盘远不到这个量）。
- **写文件句柄是全局单例**：app ABI 的 `write` 不带句柄，同一时刻只有一个写流。打开新的
  `w` 文件时会自动 flush/close 上一个，所以顺序写多个文件没问题；但不支持“同时打开 A、B
  两个写句柄交错写”（后开的会把先开的关掉）。要真正支持多句柄得给 ABI 加 handle 参数。
- **FAT12 表项布局是 MiniOS 自洽的非标准紧凑形式**：内核 `fat12.c` 与打包脚本
  `make_fat12.py` 都用 `cluster*3` 作为 FAT 表项字节偏移（标准 FAT12 是 `cluster*3//2`，
  每簇占 1.5 字节）。两边一致，所以 MiniOS 内部读写、多簇大文件（PY.BIN 112 KB、
  HZK16 261 KB）都正常；代价是生成的 `c.img` 不能被 Windows/Linux 的标准 FAT 工具直接
  挂载识别。该布局下 FAT 表约在 1536 簇（≈3 MB 数据）后会越过声明的 9 扇区 FAT 区，
  当前 6 MB 镜像只用了几百簇，远未触及；若以后要让镜像能被外部系统挂载，需要把内核和
  打包脚本一起改成标准 `cluster*3//2` 并全量回归。
- **脚本上限 24 KB**，REPL 行缓冲 128 字节。
- 默认最小编译档，`MINIMUM` 会裁掉 `min`/`max`/`slice`/`enumerate`/`reversed` 以及字符串
  `%` 运算符等；前五个已在 `mpconfigport.h` 里显式打开，字符串 `%` 由
  `MICROPY_PY_BUILTINS_STR_OP_MODULO=1` 单独打开（`"%.2f" % x`、`"%d" % n` 可用）；
  其余（`property`、`filter`、`zip`、`class` 的自定义魔术方法等）仍按最小编译档处理。

### 26.5 重新构建

MicroPython 源码不在交付包里（体积原因），要重新构建得自己放一份：

```bash
git clone --depth 1 https://github.com/micropython/micropython ../micropython
# 32 位静态库（浮点链接需要；Ubuntu/Debian，需先 dpkg --add-architecture i386）：
sudo apt-get install -y gcc-multilib libc6-dev-i386
make pymod        # 编出 PY.BIN 并拷进 build/apps/
make              # 重建 c.img 和 raw 镜像
```

云沙箱会在会话间重建、清空系统盘（`/usr/lib32`、apt 包、`/tmp` 都不保留，只有项目目录
持久），所以 `mp-port/toolchain-i386/` 里持久化了一份 32 位静态库（`libm.a`/`libc.a`/
`libgcc.a`）。`Makefile` 检测到这份目录就优先用它，没有时才回退到系统 `/usr/lib32` 与
`/usr/lib/gcc/.../32` 路径，重建沙箱后不必再装 multilib 也能编译。

端口文件在 `../mp-port`：`Makefile`、`main.c`（入口 + 脚本执行 + REPL）、`hal.c`
（syscall 封装、输出、键盘、bump malloc）、`vfs_minios.c`（FAT12 上的 VFS，约 522 行，
含路径规范化与目录操作）、`mpconfigport.h`、`lib/float_compat.c`（浮点裸机桩）、
`include/`（自写头，含补全后的 `math.h`）。内核侧的路径解析和 0x13–0x17 在 `src/app.c`
（约 687 行）。改了内核 syscall 记得两边一起重建：`make` 出内核、`make pymod` 出 app。

### 26.6 double 浮点是怎么打通的（2026-12-16）

上一版为绕开缺失的 32 位软浮点库，把 `MICROPY_PY_BUILTINS_FLOAT` 关了，`3.14` 直接报错。
这一版接上硬件 x87 浮点和 32 位静态数学库，`PY.BIN` 从 105080 字节增到 **114188 字节**
（约 112 KB，仍远低于 256 KiB 应用上限）。QEMU 端到端 **37/37 PASS、0 FAIL**。

**链接与 FPU**

- 编译选项从 `-mno-80387` 改成 `-mfpmath=387`，gcc 直接发 x87 指令；`_start` 最前面调
  `fpu_init()`（内联 `fninit`，控制字 0x037F：异常全掩码、就近舍入），使 `1.0/0.0` 得到
  Inf 而不是触发硬件异常。
- 用 `gcc-multilib` + `libc6-dev-i386` 提供的 32 位静态库 `/usr/lib32/libm.a`、
  `/usr/lib32/libc.a`、`/usr/lib/gcc/x86_64-linux-gnu/<ver>/32/libgcc.a`，以绝对路径 +
  `--start-group/--end-group` 静态链接。`/usr/lib32` 里同时有 `libm.so`/`libc.so` 链接脚本，
  裸机用不了动态库，必须显式指定 `.a`。
- **不链完整 `libc.a`**：它会连锁拖入 `_Unwind_Resume`、`_end`、TLS、`pthread_once`、
  malloc 等裸机没有的符号。只链 `libm.a` + `libgcc.a`，缺的符号在 `lib/float_compat.c`
  里自写桩：`isnan/isinf/signbit/copysign/nan` 用 IEEE754 位操作实现，`__errno_location`/
  `errno`/`_dl_x86_cpu_features`/`__stack_chk_fail` 补齐。
- glibc 的 `fmod`/`pow` 包装器引用线程局部 `errno`（`%fs` TLS），裸机没有 TLS；在
  `float_compat.c` 用强符号 `fmod`/`pow` 直接调纯计算核心 `__ieee754_fmod`/`__ieee754_pow`，
  绕开带 TLS 的 `w_fmod.o`/`w_pow.o`。

**两个隐蔽的编译/配置坑**

1. **`math.h` 缺原型导致返回值取错寄存器**。端口自带的 `include/math.h` 早期只声明了
   `fabs/floor/ceil/sqrt/pow`，漏掉 `fmod/nearbyint/copysign/round/trunc/nan/isnan/isinf/
   signbit` 等。`-nostdinc` 下未声明函数被 C 隐式声明成“返回 int”，而 i386 ABI 里 double
   经 x87 `ST(0)` 返回、int 经 EAX，调用方从 EAX 取到地址/残留垃圾——表现为
   `round(3.7)` 得到 `3552001`、`10.5 % 3.0` 得到 `3564064.0` 这类非正规数；`pow/floor`
   因有原型而正确，`isnan/isinf/signbit` 因恰好返回 int 才没暴露。把 `math.h` 重写为完整
   C99 double 原型集（`INFINITY/NAN/HUGE_VAL` 用 `__builtin_inf()/__builtin_nan("")`，
   分类函数用 `static inline` + union 位操作）后全部恢复。
2. **字符串 `%` 被 MINIMUM 档关闭**。`MICROPY_PY_BUILTINS_STR_OP_MODULO` 默认要求
   `MICROPY_CONFIG_ROM_LEVEL_AT_LEAST_CORE_FEATURES`，而端口用 `MICROPY_CONFIG_ROM_LEVEL_MINIMUM`，
   于是 `objstr.c` 的 `MP_BINARY_OP_MODULO` 分支不编译，`"%.2f" % x` 抛
   `TypeError('unsupported type for operator',)`。在 `mpconfigport.h` 显式
   `#define MICROPY_PY_BUILTINS_STR_OP_MODULO (1)` 后可用。

**实测覆盖（37 项，QEMU 串口汇总 `37 passed, 0 failed`）**

算术与 `0.1+0.2` 误差、`**` 幂（含 `2**0.5`、`2**-1`）、`round/int/float/str/abs` 转换、
`%` 取模（含负数 `−10.5 % 3.0 = 1.5`）、`%.2f/%.3f` 格式化、`inf/nan`（`float("inf")`、
`nan != nan`、`inf-inf` 得 NaN）、除零抛 `ZeroDivisionError`（`1.0/0.0` 与 `0.0/0.0` 都抛，
Python 语义下后者不是 NaN）、`1e200`/`1e-200` 量级不溢出/不下溢。测试脚本预置进 C 盘、
QMP 只敲 `app py.bin floattest.py`，跑完即从镜像移除、不进交付包；截图 `shots/py-float.png`。

## 27. 3.0 正式版追加：局域网聊天 chat、1 GB FAT16 磁盘、桌面与更新设置（2026-12-19）

这一节记录 3.0 定稿（版本号 `3.0`）前后新增的内容，细节见 `docs/release-notes-3.0.md` 第 24–28 节。

- **局域网文字聊天 `chat`**（`src/chat.c`）：shell 输入 `chat` 或桌面按 `c` / 点“聊天”图标进入。UDP 51515，
  帧 `"MCHT"+type+pad+seq(BE16)+len(BE16)+pad2+data`（type 1 HELLO / 2 MSG / 3 ACK，UTF-8 ≤120 字节，
  按字符边界截断）；HELLO 等待期 500 ms、配对后 2 s；MSG 带 8 格去重窗口、ACK 与最多 6 次重传；
  只接受来自所填对端地址、源端口 51515 的合法包。界面随语言设置中英文切换。
  跨端客户端（`chat-portable/`，v1.0 发布版）：Windows 单文件 exe、Android APK、Linux 终端版，协议相同。
- **1 GB 磁盘镜像**（`tools/build_image.py` + `tools/make_fat12.py` + `src/diskmgr.c`）：C: 为 FAT16（约 1017 MiB，
  32 KiB 簇），D: 6 MiB；`diskman_run()` 可在保留文件的前提下伸缩 C:/D:。`make` 产出 `build/mini-os.raw`（1 GiB）
  与 `build/mini-os.vhdx`。
- **tulip 网卡驱动**（`src/tulip.c`）：Hyper-V 模拟的 21140 偶发 TX 卡住时，检测到描述符长期被占用就用软复位
  重新初始化控制器（`tl_hw_init`），并在串口打印 CSR5/CSR6/Tx 描述符现场；CSR6 补 21143 的 must-be-one 位。
- **桌面**：开始菜单去掉了 “MiniOS 98” 左侧竖条；关于/帮助文案改为 MiniOS 3.0。
- **更新设置**（`src/update.c` + `src/desktop.c`）：开始 > 设置 里新增 `开机自动检查更新：开/关`（持久化到
  `C:\UPDATE.CFG`，默认开；关闭后 `update_boot_check()` 直接跳过并打印一行提示）和 `立即检查更新`（桌面内手动跑
  `update_run("", 1)`，结束按任意键返回桌面）。


## 28. UEFI 启动（BOOTX64.EFI）

从这一版开始，同一个 `mini-os.raw` / `mini-os.vhdx` 既可以用传统 BIOS/MBR 启动，也可以用 64 位 UEFI 启动；两种方式最后都跳到 `0x100000` 的 32 位内核。

- **加载器**：`src/uefi/bootx64.c`、`src/uefi/efi.h`、`src/uefi/jump32.S`、`src/uefi/font8x16.h`；构建产物 `build/BOOTX64.EFI`，由 `make` 通过 `--efi` 写入 C: 盘的 `\EFI\BOOT\BOOTX64.EFI`。
- **找内核**：枚举所有 `EFI_BLOCK_IO_PROTOCOL` 句柄（跳过逻辑分区与非 512 字节块），读取 LBA0，检查 `55 AA` 和 MBR `0x1B2` 处的 `0xB07C` 标记；从 MBR `0x1B0` 读内核扇区数，用 `AllocatePages(AllocateAddress)` 预留 `0x100000..0x800000`，再从 LBA1 起按 32 扇区块读入内核。加载器不依赖分区文件系统驱动，所以内核自更新只改 LBA1 起的裸内核和 MBR 扇区计数字段时仍然兼容。
- **从 UEFI 交给内核**：通过 `SystemTable->ConfigurationTable` 取 ACPI RSDP 低 4 GB 地址，`ExitBootServices` 后切回 VGA 80×25 文本模式、上传 8×16 字体与标准 DAC 调色板，再通过自带 GDT 进入 32 位保护模式、清分页，把 RSDP 地址和 UEFI 握手标记写到低内存 `0x7D00/0x7D04`，并让内核走 ATA PIO（不发 BIOS INT 13h），最后跳到 `0x100000`。
- **内核配套修改**：`acpi.c` 优先采用 UEFI 传来的 RSDP；IME 数据（PINYIN.DAT / HZK16 / U2G.BIN）上移到 `0x900000/0x980000/0x9D0000`，避开 OVMF 的 ACPI NVS 区域（`0x806000`、`0x810000` 附近）；`system.c` 修复关机候选值去重逻辑把 DSDT 给出的 `SLP_TYP=0` 跳过的问题（OVMF 下 PM1a_CNT 在 `0xB004`，以前只写了错误的 typ=5）；内核启动时把 PIT 通道 0 重新编程为 65536 满周期计数，修复 OVMF 改过 PIT 重装值导致 `ping` 和更新 [Y/N] 超时立即到期的问题；更新器 `IMAGE_CAP` 从 160 KiB 提到 512 KiB，能装下当前 332 KiB 的 `kernel.bin`。
- **已验证（Linux QEMU + OVMF x64，256 MiB 内存）**：OVMF 自动找到并启动 `BOOTX64.EFI`，进入 MiniOS 桌面（字体、调色板、鼠标、键盘正常）；Shell `ver` 显示 3.0；`shutdown` 通过 ACPI S5 正常让 QEMU 退出；拼音输入法（`pinyin on`，输入 `ni` 提交“你”）、`app PY.BIN DESKTOP/HELLO.PY`、`cc HELLO.C` 均正常；tulip 网卡拿到 DHCP `10.0.2.15`，`ping 10.0.2.2` 有回复，开机检查和 `update` 能访问 GitHub 并判断已是最新；用本地 HTTP 服务器提供 9.9 测试内核，`update 10.0.2.2:8000/update.txt` 下载并校验 sha256 后成功写入内核（MBR 内核扇区数 649 → 651，C:/D: 分区字节不变）。
- **BIOS 回归**：QEMU BIOS 下桌面、`ping`、拼音输入、MicroPython、`cc`、`shutdown` 全部通过，原 BIOS/MBR 启动路径保留。
- **未在真实 Hyper-V 第二代虚拟机上实测**：OVMF 路径已验证；Hyper-V 第二代属于 UEFI 环境，理论上可启动同一镜像，但需要关闭 Secure Boot（加载器未签名），且实际固件行为可能不同，不能把 QEMU 结果当作 Hyper-V 实测结论。


## 29. 鼠标划过中文不再改字

- **问题**：桌面/Shell 的软件鼠标指针在文本模式下用“反色当前 VGA 字符单元”的方式绘制，并且擦除时调用的是 `vga_put_char_at()`。该函数会把属性 bit 3 清掉（对 ASCII 是亮度位，但在中文模式下 bit 3 是汉字字库页选择位），所以指针扫过汉字所在的某个 8×16 半格时，会把半格切到另一张字库页，看起来就是汉字变样；离开后恢复也仍被清掉 bit 3，字就永久变了。汉字由两个相邻单元拼成，只压到其中一个半格也会出现半个字错乱。
- **修正**：`vga.c` 新增不修改属性的原始单元写入 `vga_write_cell_raw()`；`mouse.c` 的 `mouse_render()` 反色时保留属性 bit 3（只交换前景/背景颜色位），`mouse_erase()` 用原始单元恢复完整属性。
- **实测**：QEMU 下在中文 Shell 输出 `help` 后让软件指针逐行扫过全部 80×23 个文字单元再移开，对比 VGA 显存 `0xB8000` 前后快照：除状态栏外 0 个单元变化，汉字字库页单元数量前后均为 316，汉字显示恢复正常。


## 30. 版本 3.0.1（2026-12-19）

`ver` 显示 `MiniOS 32-bit bare-metal shell v3.0.1`，桌面“关于”显示 `MiniOS 3.0.1 Desktop`。本版新增 UEFI 启动并修复鼠标划过中文改字，完整说明见 `docs/release-notes-3.0.1.md`。

## 31. 版本 3.1（2026-12-20）

`ver` 显示 `MiniOS 32-bit bare-metal shell v3.1`，桌面“关于”显示 `MiniOS 3.1 Desktop`。本版新增分区内安装、MBR/GPT 安装器与 BIOS/UEFI 分区启动，完整说明见 `docs/release-notes-3.1.md`。


## 32. 分区内安装（UEFI + BIOS/MBR 链式启动，支持 MBR 与 GPT）

从这一版起，除了把 1 GiB 的 `mini-os.raw` / `mini-os.vhdx` 整盘写入磁盘外，还可以把 MiniOS 安装进普通磁盘上的一个分区（建议 2 GiB 或更大，最小 1 GiB），不影响其他分区。分区表支持 **MBR 主分区（1..4）** 与 **GPT 分区**。

- **分区镜像**：`make` 生成 `build/mini-os-part.img`（正好 1 GiB = 2097152 扇区）。相对分区起点 LBA 0 是可直接被 UEFI 固件挂载的 FAT16 `C:` 盘（2082816 扇区，含 `\EFI\BOOT\BOOTX64.EFI`），接着是 6 MiB 的 `D:` 盘（相对 LBA 2082816，12288 扇区），分区尾部相对 LBA 2095104 起是 1 MiB 内核保留区（当前内核 650 扇区）。
- **BIOS/MBR 启动**：FAT16 分区引导扇区里写入 `build/vbr.bin`（从扇区偏移 `0x3E` 开始）。VBR 用 INT 13h 扩展读从“分区绝对起始 LBA + 2095104”读取裸内核，进入 32 位保护模式后把分区基址写入低内存 `0x7E00`、magic `0x54524150` 写入 `0x7E04`；内核 `diskio` 检测到该 magic 后自动给所有 LBA 加上分区基址。MBR 分区引导管理器只需像普通分区一样链式加载该分区的 VBR 即可（例如 GRUB `chainloader +1`、EasyBCD 的 Linux/BSD 或自定义链式项等）。
- **UEFI 启动**：`BOOTX64.EFI` 会读取该分区的分区引导扇区，识别 `0xB07C` 与 `PART` magic，把同一分区相对 LBA 2095104 的内核加载到 `0x100000`，并通过跳转代码写入同样的 `0x7E00/0x7E04` 交接信息。固件启动项指向该分区的 `\EFI\BOOT\BOOTX64.EFI`，注意关闭 Secure Boot（加载器未签名）。
- **安装器**：`tools/install_partition.py` 默认只做 dry-run，加 `--write` 才写入；自动识别 MBR/GPT。MBR 支持 `--partition 1..4`（按主分区表项）或 `--start-lba/--size-sectors`，默认把分区类型设为 `0xEF`（`--type 0x06` 可保持 FAT16 类型）；GPT 支持 `--partition 1..128`（按 GPT 分区项），默认把类型设为 EFI System Partition GUID（`--gpt-type keep` 可保持原类型），并同步更新主/备 GPT 表与 CRC。要求目标分区至少 1 GiB，写入前会擦除该分区原内容；只写目标分区和分区类型字段，不改引导代码和其他分区。示例：

  ```bash
  # MBR 主分区
  python3 tools/install_partition.py --disk disk.raw --partition 3
  python3 tools/install_partition.py --disk disk.raw --partition 3 --type 0x06 --write
  # GPT 分区（自动把分区类型设为 ESP，同时更新主/备 GPT 和 CRC）
  python3 tools/install_partition.py --disk gpt-disk.raw --partition 3 --write
  ```

  注意：MBR 扩展/逻辑分区不支持，GPT 分区要求起始 LBA 小于 2^32（MiniOS BIOS VBR 的 32 位 LBA 限制）；在 Windows 上直接写 `\\.\PhysicalDriveN` 需要管理员权限且可能被系统卷占用，建议在 Linux/PE 环境下操作并先备份分区表。
- **分区模式限制**：内核串口会打印 `disk: partition install mode (relative LBA base applied)`；此时 `disk` 命令拒绝调整分区大小（打印 `disk: resizing is not available in partition install mode.`）。自更新只改该分区尾部相对 LBA `2095104` 起的内核区和该分区引导扇区的内核扇区数字段，不会碰 `C:` 文件区。
- **GPT 说明**：UEFI 可以直接从 GPT 分区启动（OVMF 实测 GPT 分区 3 写入镜像并设为 ESP 后进入 MiniOS 桌面，`C:/D:` 挂载正常）；主/备 GPT 头和 CRC 都会由安装器更新。BIOS 侧的 VBR 本身不依赖 MBR 分区表，只要有 GPT 感知的引导器（如带 `part_gpt` 的 GRUB）按该分区起始 LBA 链式加载它的 VBR 即可；传统 MBR 引导代码不能直接解析 GPT。GPT 分区起始 LBA 必须小于 2^32。
- **已验证（QEMU / OVMF x64）**：BIOS 链式加载 MBR 分区与 GPT 分区 VBR 均进入桌面，串口显示分区模式且 `ver`/`dir` 正常；UEFI 启动 MBR 分区与 GPT 分区均进入桌面并成功挂载 `C:/D:`；独立 `mini-os.raw` 的 BIOS 与 UEFI 启动均回归通过；分区模式下 `mkdir PERSIST` 重启后仍存在；本地 HTTP 自更新成功写入 652 扇区内核并更新分区引导扇区计数字段。真实 Windows 物理盘上的 `\\.\PhysicalDriveN` 写入未在本环境实测。
