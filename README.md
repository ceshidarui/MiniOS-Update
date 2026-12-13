# MiniOS

**A 32-bit x86 bare-metal operating system written from scratch — no Linux, no GRUB, no libraries.**

[🌐 Website](https://ceshidarui.github.io/MiniOS-Update/) · [⬇ Latest release](https://github.com/ceshidarui/MiniOS-Update/releases/latest) · [📦 All releases](https://github.com/ceshidarui/MiniOS-Update/releases)

Boots straight from a 512-byte MBR into 32-bit protected mode, brings up its own disk, filesystem, shell, editor and TCP/IP stack, and can update its own kernel over HTTPS. Every layer below the boot sector — ATA, FAT12, ARP/IP/TCP, DHCP, DNS, HTTP and a TLS 1.2 client with AES-128-GCM, P-256 ECDHE and RSA signature verification — is implemented in this repository's source, in NASM assembly and freestanding C.

- Kernel binary: ~112 KB (114946 bytes), 16 MiB disk image, runs in a 32 MB VM
- Written by one person, [Mr_78](https://github.com/ceshidarui), as a learning project
- Source code ships in every release zip under `src/`

---

## What it does

| Layer | Implementation |
| --- | --- |
| Boot | 512-byte MBR → 32-bit protected mode, no bootloader, no multiboot |
| Memory | Flat segments, no paging, no heap — static buffers only |
| Display | VGA text 80×25, output mirrored to COM1 for headless testing |
| Input | PS/2 keyboard and PS/2 mouse, both polled (no interrupts) |
| Storage | ATA PIO, 16 MiB disk, FAT12 with two partitions (`C:` and `D:`) |
| Shell | DOS-like: `dir cd type del mkdir rd ren edit run ver help netinfo ping update exit` (`exit` powers the machine off through ACPI S5: RSDP → RSDT/XSDT → FADT `PM1a_CNT`, `\_S5` parsed from the DSDT) |
| Editor | Full-screen DOS-style text editor, arrow keys, Ctrl+S / Ctrl+Q, mouse cursor positioning |
| Scripting | `.BAT` Windows-CMD common-subset interpreter: `goto`/labels, `if exist`/string/`errorlevel`, `for` list/wildcard/`/l`/`/d`/`/f`/`/r`, `set`/`set /a`/`set /p`/`%VAR%`/`!VAR!`, `%~dp0`-style modifiers, `shift`, nested `call`, `exit /b`, `&`/`&&`/`||` chains, `|` pipes with built-in `find`/`findstr`/`sort`/`more`, multi-line `( )` blocks and `if ... else` |
| C interpreter | `cc FILE.C` — lexer, recursive-descent parser, tree-walking evaluator; ints, control flow, functions, recursion, `printf` |
| NIC | RTL8139 and DEC 21140 (tulip), both polled; tulip is what Hyper-V's "Legacy Network Adapter" emulates |
| Network | ARP, IPv4, ICMP echo, UDP, DHCP client, DNS resolver, polled TCP with PIT-based timeouts |
| HTTP | HTTP/1.1 client, `Content-Length` and chunked transfer encoding |
| TLS | TLS 1.2 client: AES-128-GCM, ECDHE P-256, ECDSA P-256, RSA PKCS#1 v1.5 (SHA-256) signature verification, SNI, hostname matching |
| Self-update | Fetch the manifest over HTTPS, compare versions, download `kernel.bin`, verify SHA-256, rewrite only the MBR counters and the kernel sectors — your files are never touched |

## Try it

The fastest way is a released disk image; both QEMU and Hyper-V work.

```bash
# QEMU (any host)
qemu-system-i386 -m 64M -drive format=raw,file=mini-os.raw,if=ide,index=0 \
                 -netdev user,id=n0 -device rtl8139,netdev=n0

# or with the NIC Hyper-V uses, to exercise the tulip driver
qemu-system-i386 -m 64M -drive format=raw,file=mini-os.raw,if=ide,index=0 \
                 -netdev user,id=n0 -device tulip,netdev=n0
```

Hyper-V (Generation **1**, IDE controller, 32 MB RAM): attach `mini-os.vhdx`, add a **Legacy Network Adapter** connected to a switch, and turn MAC spoofing on for that adapter:

```powershell
Set-VMNetworkAdapter -VMName "<vm>" -Name "Legacy Network Adapter" -MacAddressSpoofing On
```

Building from source needs `nasm`, a GCC that can target 32-bit (`gcc -m32`) and `qemu-img`:

```bash
make          # builds build/kernel.bin, mini-os.raw and mini-os.vhdx
make run      # boots it in QEMU
```

## How updates are distributed

This repository is the update channel. Each release publishes a zip (source + raw + vhdx), and `update.txt` / `kernel.bin` / `manifest.json` in the repo root are what the OS reads at boot:

1. On boot the kernel tries `update.txt` from a list of sources — `raw.githubusercontent.com`, jsDelivr, and two GitHub proxies — retrying each three times before moving on, because the canonical host is often cut mid-handshake on some networks.
2. If the remote version is newer it asks `Download and install now? [Y/N]`.
3. `kernel.bin` is downloaded from whichever source answered, checked against the SHA-256 in the manifest, and only then written to disk.

`check-update.ps1` is the same idea for Windows hosts: pure PowerShell, no Python, no GitHub login.

## Honest limitations

- Single task, no paging, no user mode — this is an educational kernel, not a protected system.
- The TLS client verifies the server certificate's name and the handshake signature, but **does not walk the chain to a trusted root**. Don't trust it with secrets.
- Only two NIC models are supported, and no wireless.
- Tested on QEMU 6.2 / 11.1 and on Hyper-V Generation 1; other hypervisors are untested.

---

# 中文说明

**MiniOS 是一个从零手写的 32 位 x86 裸机操作系统——没有 Linux，没有 GRUB，不链接任何库。**

[🌐 官网](https://ceshidarui.github.io/MiniOS-Update/) · [⬇ 最新版本](https://github.com/ceshidarui/MiniOS-Update/releases/latest) · [📦 全部版本](https://github.com/ceshidarui/MiniOS-Update/releases)

从 512 字节的 MBR 直接进保护模式，自己带起磁盘、文件系统、Shell、编辑器、TCP/IP 协议栈，还能通过 HTTPS 给自己换内核。引导扇区以下的每一层——ATA、FAT12、ARP/IP/TCP、DHCP、DNS、HTTP，以及一个带 AES-128-GCM、P-256 ECDHE 和 RSA 签名验证的 TLS 1.2 客户端——都是本仓库源码里用 NASM 汇编和 freestanding C 写出来的。

- 内核约 112 KB（114946 字节），16 MiB 磁盘镜像，32 MB 内存的虚拟机里就能跑
- 由 [Mr_78](https://github.com/ceshidarui) 一人完成的学习项目
- 每个 release 的 zip 里都带全部源码（`src/`）

## 能力一览

| 层次 | 实现 |
| --- | --- |
| 引导 | 512 字节 MBR → 32 位保护模式，没有二级引导器 |
| 内存 | 平坦段，无分页、无堆，全部静态缓冲 |
| 显示 | VGA 文本 80×25，输出同时镜像到 COM1，方便无头测试 |
| 输入 | PS/2 键盘与 PS/2 鼠标，纯轮询，不占用中断 |
| 存储 | ATA PIO，16 MiB 磁盘，FAT12 双分区（`C:` 和 `D:`） |
| Shell | DOS 风格：`dir cd type del mkdir rd ren edit run ver help netinfo ping update exit` |
| 编辑器 | 全屏 DOS 风格文本编辑器，方向键、Ctrl+S / Ctrl+Q，支持鼠标点击定位 |
| 脚本 | `.BAT` Windows CMD 常用语法子集解释器：`goto`/标签、`if exist`/字符串/`errorlevel`、`for` 列表/通配/`/l`/`/d`、`set`/`%VAR%`/`%CD%`、`shift`、嵌套 `call`、`exit /b` |
| C 解释器 | `cc FILE.C`：词法分析 + 递归下降语法树 + 树遍历执行，支持整型、分支循环、函数与递归、`printf` |
| 网卡 | RTL8139 与 DEC 21140（tulip），都是轮询驱动；tulip 正是 Hyper-V「旧版网络适配器」模拟的芯片 |
| 网络 | ARP、IPv4、ICMP echo、UDP、DHCP 客户端、DNS 解析、基于 PIT 计时的轮询 TCP |
| HTTP | HTTP/1.1 客户端，支持 `Content-Length` 与 chunked |
| TLS | TLS 1.2 客户端：AES-128-GCM、ECDHE P-256、ECDSA P-256、RSA PKCS#1 v1.5（SHA-256）验签、SNI、主机名匹配 |
| 自更新 | HTTPS 拉清单 → 比版本 → 下载 `kernel.bin` → 校验 SHA-256 → 只重写 MBR 计数与内核扇区，用户文件一个字节都不动 |

## 怎么跑

最快的方式是直接下 release 里的镜像，QEMU 和 Hyper-V 都能用。

```bash
# QEMU（任意平台）
qemu-system-i386 -m 64M -drive format=raw,file=mini-os.raw,if=ide,index=0 \
                 -netdev user,id=n0 -device rtl8139,netdev=n0

# 想试 Hyper-V 用的那张网卡，就把设备换成 tulip
qemu-system-i386 -m 64M -drive format=raw,file=mini-os.raw,if=ide,index=0 \
                 -netdev user,id=n0 -device tulip,netdev=n0
```

Hyper-V（**第一代**，IDE 控制器，32 MB 内存）：挂上 `mini-os.vhdx`，加一块「旧版网络适配器」并接入虚拟交换机，然后给这块适配器打开 MAC 欺骗：

```powershell
Set-VMNetworkAdapter -VMName "<虚拟机名>" -Name "旧版网络适配器" -MacAddressSpoofing On
```

从源码构建需要 `nasm`、能编译 32 位的 GCC（`gcc -m32`）和 `qemu-img`：

```bash
make          # 生成 build/kernel.bin、mini-os.raw、mini-os.vhdx
make run      # 在 QEMU 里启动
```

## 更新是怎么分发的

本仓库就是更新通道。每个版本发布一个 zip（源码 + raw + vhdx），仓库根目录的 `update.txt`、`kernel.bin`、`manifest.json` 是系统开机时真正读取的东西：

1. 开机时依次向多个源要 `update.txt`——`raw.githubusercontent.com`、jsDelivr 和两个 GitHub 反代，每个源重试三次再换下一个，因为在部分网络下官方域名经常在握手途中被掐断。
2. 远端版本更新就弹 `Download and install now? [Y/N]`。
3. `kernel.bin` 从应答的那个源下载，先核对清单里的 SHA-256，通过了才落盘。

`check-update.ps1` 是给 Windows 宿主机用的同一套逻辑：纯 PowerShell，不需要 Python，也不需要登录 GitHub。

## 说明与限制

- 单任务、无分页、无用户态——这是个教学内核，不是安全隔离的系统。
- TLS 客户端校验服务器证书的主机名与握手签名，但**没有沿证书链验证到受信任根**，别拿它传敏感信息。
- 只支持两种网卡型号，没有无线。
- 只在 QEMU 6.2 / 11.1 与 Hyper-V 第一代上验证过，其它虚拟化平台未测试。

---

## 目录内容

- `update.txt`：更新清单（最新版本号、内核文件名与 SHA-256），系统开机直接读这个。
- `manifest.json`：完整版本清单（版本号、发布说明、文件大小、SHA-256、下载地址），官网与脚本使用。
- `kernel.bin`：当前版本内核镜像，供自更新下载。
- `check-update.ps1`：Windows 宿主机侧的检查脚本，纯 PowerShell。
- `docs/`：官网静态页面（GitHub Pages）。
- 每个 Release 附带的 zip 里是完整工程：`src/`（全部汇编与 C 源码）、`tools/`、`Makefile`、`README.md`、`build/`（kernel.bin、raw、vhdx）。

> 本仓库替代早期的自建局域网 / 公网更新服务器：不需要公网 IP，不需要常年开机挂服务，也不会把家庭宽带直接暴露在公网。
