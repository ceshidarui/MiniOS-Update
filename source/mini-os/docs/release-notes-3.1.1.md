# MiniOS v3.1.1 发布说明

版本号：`3.1.1`（`ver` 显示 `MiniOS 32-bit bare-metal shell v3.1.1`，桌面“关于”显示 `MiniOS 3.1.1 Desktop`）。

v3.1.1 是 v3.1 的修复版，集中解决 UEFI 启动与磁盘访问问题：修掉 OVMF/q35 上 UEFI 启动后屏幕停在固件占位图（“Guest has not initialized the display (yet).”）的黑屏问题；新增 AHCI（SATA）驱动，让 UEFI 下 C:/D: 能正常挂载；内核与加载器统一搬到 32 MiB（0x02000000），并新增 Windows Boot Manager 链式启动入口 BOOTX64.WIN.EFI（实验性）。

## 1. UEFI 文本模式修复（黑屏 / 占位图）

现象：OVMF 直启 `\EFI\BOOT\BOOTX64.EFI` 后内核其实已经在跑（串口有 `MiniOS kernel started`），但屏幕一直显示固件的占位文字 “Guest has not initialized the display (yet).”。

根因：VGA Misc Output Register（读 0x3CC / 写 0x3C2）的 bit0（IOAS）决定 CRTC 端口是 0x3D4/0x3D5（彩色）还是 0x3B4/0x3B5（单色）。QEMU/OVMF 下该寄存器复位值为 0，旧代码写回时把 bit0 清成了 0，VGA 进入单色寻址，后续 25 个 0x3D4/0x3D5 写入全部被丢弃，80×25 文本模式没有设上。BIOS 路径一直写 `0x63`（bit0=1），所以此前只在 UEFI 下暴露。

修复：

- `src/uefi/bootx64.c` `vga_text_mode()`：写回 Misc 前先 `misc = inb(0x3CC) | 0x03`（IOAS=1 彩色寻址 + bit1 显存使能）；非 Hyper-V 再清 bit3..2 选 25 MHz 字符时钟，Hyper-V 保留固件设好的时钟位（25 MHz 切换在 Hyper-V 上是致命的）。
- `src/vga.c` `vga_init()`、`src/lang.c` 的同类读改写也补 `| 0x03`，不再是裸 `& ~0x0C`。
- 结果：q35 + OVMF 直启 UEFI 后直接进入 640×400 文本桌面。

## 2. 内核搬到 0x02000000（32 MiB）

- `src/kernel.ld`、`src/uefi/jump32.S`、`src/uefi/bootx64.c`、`src/vbr.asm`、`src/mbr.asm` 的内核链接/加载地址由 `0x00100000` 统一改为 `0x02000000`，避开 UEFI 下固件与 Windows Boot Manager 占用的低内存，同时仍在输入法数据区 0x900000 以下。
- `bootx64.c` 用 `AllocatePages(AllocateAddress)` 在 0x02000000 预留 1792 页（0x02000000..0x02700000）。
- `tools/check_layout.py` 改为按“起始地址 + 7 MiB 保留区”校验，并额外检查内核不与 IME 数据区 0x900000..0xA00000 重叠。

## 3. 新增 AHCI（SATA）磁盘驱动

问题：q35 的 SATA 控制器是 ICH9 AHCI，没有 legacy IDE 0x1F0 端口，而内核只有 ATA PIO；BIOS INT 13h 在 UEFI 下又不可用，所以 `fat_mount` 失败，串口报 `failed to mount C: partition` / `D: partition`，桌面看不到 C: 里的文件。

- 新增 `src/ahci.c` / `src/ahci.h`：轮询式单端口驱动。PCI 总线 0 扫 class 0x01/0x06/0x01（AHCI）控制器，取 BAR5 作 ABAR；找 DET=3、IPM=1、SIG=0x00000101 的 ATA 端口；按规范布置命令列表（1 KiB 对齐）、FIS 接收区（256 字节）、命令表（PRDT 在命令表偏移 0x80，单扇区 bounce buffer 物理地址直传）；READ DMA EXT(0x25) / WRITE DMA EXT(0x35) / FLUSH CACHE EXT(0xEA)；初始化时读 `probe_lba` 检查 0x55AA 选中有系统的端口。
- `src/diskio.c` / `diskio.h`：后端回退顺序 BIOS INT 13h → AHCI → ATA PIO，新增 `disk_using_ahci()`；`src/kernel.c` 串口打印 `disk backend: AHCI`。
- 验证（q35 + OVMF UEFI，GPT 分区安装）：串口 `disk backend: AHCI`，`C:/D:` 挂载成功，拼音输入法数据从 C: 载入并 READY；在 Shell 里 `mkdir AHCIW` 后用 mtools 读盘确认目录已写入 C: 分区（写路径 + FLUSH 都验证）。i440fx + OVMF 回归仍走 `disk backend: ATA PIO`，SeaBIOS 直启 raw 仍走 `disk backend: BIOS INT 13h (boot drive)`。

## 4. Windows Boot Manager 链式启动入口（实验性）

- 新增 `src/uefi/bootapp.c`、`src/uefi/bootapp_ctx.S`，与 bootx64.c / jump32.S 一起链接成 `BOOTX64.WIN.EFI`（PE subsystem 16，EFI boot application），由 `make_fat12.py --win-efi` 放到 C: 盘 `\EFI\MINIOS\BOOTX64.EFI`。
- Windows Boot Manager 以 BOOT_APPLICATION_PARAMETER_BLOCK 传参，并在私有 CR3/GDTR/IDTR/段寄存器的 application context 里运行；bootapp 在调用普通 UEFI 入口前，按描述符版本 v2/v3 恢复固件保存的完整处理器状态（CR3、GDTR、IDTR、LDTR、CS/DS/ES/FS/GS/SS），v1 只恢复 CR3。
- 新增 `tools/pe_fixup_efi.py`：构建后清掉 GNU PE 链接器生成的无导入空 `.idata` 描述符并重算 PE checksum（缺少这一步时部分 UEFI 引导器会报 0xc000007b 无效映像）；链接参数加 `--disable-high-entropy-va --disable-dynamicbase --disable-nxcompat`。
- 状态说明：`BOOTX64.WIN.EFI` 已构建并用测试证书做了 Authenticode 签名（Secure Boot 需关闭或开启测试签名），但**尚未在真实 Windows Boot Manager 上验证成功**，仅作为可试用的入口提供。

## 5. 其他

- `src/lang_glyphs.h`：补齐 22 个常用字模（两 仅 余 剩 功 即 双 填 小 帧 必 息 才 整 电 立 脑 计 调 都 须 ！）。

## 6. 产物与校验

- `kernel.bin`：334596 字节（654 扇区），SHA256 `3c6ee193d31feb868c196230a2f317ccb9d7ca4fedd140c6f995d250a746b3e6`。
- `BOOTX64.EFI`：12363 字节（subsystem 10，PE32+）。
- `BOOTX64.WIN.EFI`（签名后）：15487 字节（subsystem 16）。
- `mini-os-part.img` / `mini-os.raw` / `MiniOS-v3.1.1.vhdx`：1 GiB 整盘镜像，含最新 C:/D: 与内核。
- `update.txt` 的 `latest` 已同步为 `3.1.1`，`manifest.json` 增加 3.1.1 条目。

## 7. 已验证 / 未验证

已验证（QEMU 6.2 + OVMF x64）：

- q35 + UEFI：直启 `\EFI\BOOT\BOOTX64.EFI` → 文本桌面，`disk backend: AHCI`，C:/D: 挂载，`ver` 显示 v3.1.1，`mkdir` 写入持久化；
- i440fx + UEFI：ATA PIO 路径回归正常；
- i440fx + SeaBIOS（独立 raw，BIOS INT 13h 路径）：正常进入桌面。

未验证：真实 UEFI 硬件、Hyper-V 第二代、Windows Boot Manager 真实链式启动、Secure Boot 签名。