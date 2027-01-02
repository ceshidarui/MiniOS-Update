# MiniOS — x86 32 位裸机 FAT12 操作系统

MiniOS 是一个面向 BIOS/MBR 与传统 PC 虚拟机的 32 位裸机实验系统。它使用 NASM 汇编和 freestanding C 编写，不依赖主机 libc，包含 MBR、保护模式切换、256 项 IDT、VGA 文本输出、PS/2 键盘轮询、ATA PIO 磁盘驱动、FAT12 驱动和简易 Shell。

交付目录中已经包含编译好的：

- `build/mini-os.raw`：16 MiB 原始硬盘镜像，可直接给 QEMU 使用。
- `build/mini-os.vhdx`：由 `qemu-img` 转换生成的固定大小 VHDX，可导入 Hyper-V 第一代虚拟机。

## 1. 功能清单

- BIOS 引导，MBR 位于 LBA 0。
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
4. 代数选择 **第一代（Generation 1）**。本项目使用 BIOS/MBR，不能使用第二代 UEFI 虚拟机。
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

## 18. MiniOS 3.0 正式版与源码发布（2026-12-19）

- 正式版发布：`v3.0`（GitHub Releases 附带 `mini-os-v3.0.zip`，4004814 字节，SHA256 `d5122d42405e64bcf30df12cc2c20b4f440db2f979dad0f3d379d23c2ae82e4e`）。
- 内核 `kernel.bin` 已更新为 3.0（331900 字节，SHA256 `f76877161af4cfd8a88b294dfb50bf0b86fb22ca402a389c37e835b78212df7e`），`update.txt` 的 `latest` 同步为 `3.0`。
- 源码目录：`source/mini-os/`（内核 NASM/freestanding C 源码、Makefile、tools 打包/测试脚本、docs 发布说明）与 `source/chat-portable/`（Windows / Android / Linux / common 聊天客户端源码及 README）。
- 跨端聊天客户端：`chat-v1.0` Release 附带 `MiniOS-Chat-Windows-v1.0.exe` 与 `MiniOS-Chat-Android-v1.0.apk`，仓库根目录同样保留这两份产物。
- 完整更新说明见 `docs/release-notes-3.0.md`。


## 19. MiniOS 3.0.1 发布（2026-12-19）

- 发布 `v3.0.1`：新增 64 位 UEFI 启动（`BOOTX64.EFI`），修复鼠标指针扫过中文导致改字，并修复 ACPI 关机、OVMF PIT 超时与更新器 512 KiB 缓冲问题。
- 发布包 `mini-os-v3.0.1.zip`（4016815 字节，SHA256 `0e0173b8d003e82d37173279bf52a9d9889a36c78e18062dcf59cd572bc19a17`）；内核 `kernel.bin`（331996 字节，SHA256 `5942a97790765f049f07e70fff24828be0f33904c5fbf3de7c4b30c9b1b1b380`）；`update.txt` 的 `latest` 已同步为 `3.0.1`。
- 完整说明见 `docs/release-notes-3.0.1.md`。

## 20. MiniOS 3.1 发布（2026-12-20）

- 发布 `v3.1`：新增分区内安装、MBR/GPT 安装器，以及 BIOS/UEFI 分区链式启动；独立 raw/VHDX 启动路径保留。
- 发布包 `mini-os-v3.1.zip`（5564444 字节，SHA256 `bd15f80a2f00f5515590c11019d5eca7e998fa6995992be43b66f5a20bcafd72`）；内核 `kernel.bin`（332412 字节，SHA256 `b80916e058aaaf9197940eeea60b7909f3f27f8c9128f38c47bbe68852ee5320`）；`update.txt` 的 `latest` 已同步为 `3.1`。
- 完整说明见 `docs/release-notes-3.1.md`。

## 21. MiniOS 3.1.1 修复版发布（2026-12-29）

- 发布 `v3.1.1`：修复 UEFI 启动后黑屏/停在固件占位图（VGA Misc 寄存器 bit0 IOAS 被清 0，文本模式没设上）；新增 AHCI(SATA) 轮询驱动，q35/OVMF UEFI 下 C:/D: 正常挂载；内核链接/加载地址统一搬到 0x02000000（32 MiB）；新增 Windows Boot Manager 链式启动入口 `BOOTX64.WIN.EFI`（实验性，未真机验证）；补齐 22 个字模。
- 发布包 `mini-os-v3.1.1.zip`（5601268 字节，SHA256 `94a3c775b7432f2f2d85f229e42a12a157252f65965b697ca5e9eea8a1c7c6d8`）；内核 `kernel.bin`（334596 字节，SHA256 `3c6ee193d31feb868c196230a2f317ccb9d7ca4fedd140c6f995d250a746b3e6`）；`update.txt` 的 `latest` 已同步为 `3.1.1`。
- 完整说明见 `docs/release-notes-3.1.1.md`。
