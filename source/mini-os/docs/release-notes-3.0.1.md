# MiniOS v3.0.1 发布说明

发布日期：2026-12-19
版本号：`3.0.1`（`ver` 显示 `MiniOS 32-bit bare-metal shell v3.0.1`，桌面“关于”显示 `MiniOS 3.0.1 Desktop`）

v3.0.1 是 v3.0 的维护更新，新增 **UEFI 启动** 并修复两个影响使用的 bug，BIOS/MBR 启动路径保持不变。

## 1. UEFI 启动（BOOTX64.EFI）

- 同一个 `mini-os.raw` / `MiniOS-v3.0.1.vhdx` 既可以用传统 BIOS/MBR 启动，也可以用 64 位 UEFI 启动；两种方式最后都进入 `0x100000` 的同一份 32 位内核。
- 新增 64 位 UEFI 加载器：`src/uefi/bootx64.c`、`efi.h`、`jump32.S`、`font8x16.h`；`make` 生成 `build/BOOTX64.EFI`，写入 C: 盘 `\EFI\BOOT\BOOTX64.EFI`。
- 加载器枚举 `EFI_BLOCK_IO_PROTOCOL`，检查 MBR `55 AA` 与 `0x1B2` 的 `0xB07C` 标记，读取 `0x1B0` 的内核扇区数，把 LBA1 起的裸内核读到 `0x100000`（预留 `0x100000..0x800000`）；通过 `ExitBootServices` 退出启动服务，恢复 VGA 80×25 文本模式、8×16 字体与 DAC 调色板，经自带 GDT 切回 32 位并跳入内核。ACPI RSDP 通过 `0x7D00/0x7D04` 传给内核，`0x7D80=0xFF` 让内核走 ATA PIO。
- 配套修改：
  - `acpi.c` 优先采用 UEFI 传入的 RSDP；
  - IME 数据上移到 `0x900000/0x980000/0x9D0000`，避免覆盖 OVMF 的 ACPI NVS；
  - 修复 ACPI 关机候选列表把 DSDT 给出的 `SLP_TYP=0` 跳过的问题，OVMF 下可正常关机；
  - 启动时把 PIT 通道 0 重新编程为 65536 满周期，修复 OVMF 改过 PIT 重装值导致 `ping` 和更新确认提示立即超时；
  - 更新器镜像缓冲上限 160 KiB → 512 KiB，可容纳当前约 332 KiB 的 `kernel.bin`。
- 已在 Linux QEMU + OVMF x64（256 MiB）验证：进入桌面、鼠标键盘、Shell `ver`、`shutdown` 关机、拼音输入法、MicroPython、`cc`、tulip DHCP/`ping`、GitHub 更新检查和本地 HTTP 自更新均通过。BIOS 下同样回归通过。

## 2. 修复鼠标光标扫过中文导致改字

- 软件指针此前用 `vga_put_char_at()` 绘制/擦除反色单元，该函数会清掉 VGA 属性 bit 3；中文模式下 bit 3 是汉字字库页选择位，指针扫过汉字的某个半格会把字形切到另一张字库页，离开后也无法恢复。
- 新增 `vga_write_cell_raw()`；`mouse_render()` 反色时保留 bit 3，只交换前景/背景颜色位；`mouse_erase()` 原样恢复保存的完整 VGA 单元。
- 实测：中文 Shell 输出 `help` 后让指针逐行扫过全部 80×23 个文字单元，对比 `0xB8000` 显存快照：0 个文字单元变化。

## 3. 已知限制

- 真实 Hyper-V 第二代 UEFI 虚拟机未实测；OVMF 路径已验证，若在 Hyper-V 第二代使用需关闭 Secure Boot（加载器未签名），且当前内核走 ATA PIO，不保证能访问 SCSI 虚拟盘。
- 其余功能与限制同 v3.0，详见 `docs/release-notes-3.0.md`。
