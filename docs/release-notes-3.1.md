# MiniOS v3.1 发布说明

版本号：`3.1`（`ver` 显示 `MiniOS 32-bit bare-metal shell v3.1`，桌面“关于”显示 `MiniOS 3.1 Desktop`）。

v3.1 在 v3.0.1 的基础上新增**分区内安装**能力：MiniOS 可以装进普通磁盘上切出的一个小分区，同一套分区镜像同时支持 UEFI 启动与 BIOS/MBR 链式启动；分区表支持 MBR 主分区与 GPT。独立整盘 `mini-os.raw` / `MiniOS-v3.1.vhdx` 的传统启动路径保留。

## 1. 分区镜像布局

`make` 生成 `build/mini-os-part.img`，大小正好 1 GiB（2097152 扇区）：

- 相对分区起点 LBA 0：FAT16 `C:` 盘，2082816 扇区，内含 `\EFI\BOOT\BOOTX64.EFI`；
- 相对 LBA 2082816：FAT16 `D:` 盘，12288 扇区（6 MiB）；
- 相对 LBA 2095104 起：裸内核保留区，最多 2048 扇区（当前内核 650 扇区，332412 字节）。

## 2. 启动方式

### BIOS/MBR

分区引导扇区写入 `build/vbr.bin`。VBR 用 INT 13h 扩展从“分区绝对起始 LBA + 2095104”读取内核，进入 32 位保护模式后把分区基址写到低内存 `0x7E00`，把 `PART` magic `0x54524150` 写到 `0x7E04`。内核 `diskio` 检测到该 magic 后自动给所有 LBA 加上分区基址。

MBR 引导管理器只需像普通分区一样链式加载该分区 VBR，例如 GRUB `chainloader +1`、EasyBCD 的 Linux/BSD 或自定义链式项。

### UEFI

`BOOTX64.EFI` 读取分区引导扇区，识别 `0xB07C` 标记与 `PART` magic，把同一分区相对 LBA 2095104 的内核加载到 `0x100000`，再通过跳转代码写入同样的 `0x7E00/0x7E04` 交接信息。固件启动项指向该分区的 `\EFI\BOOT\BOOTX64.EFI`。

## 3. 安装器

`tools/install_partition.py` 默认 dry-run，加 `--write` 才写入；自动识别 MBR/GPT。

- MBR：支持 `--partition 1..4`，或 `--start-lba/--size-sectors`；默认类型设为 `0xEF`，`--type 0x06` 可保持 FAT16 类型。
- GPT：支持 `--partition 1..128`；默认类型设为 EFI System Partition GUID，`--gpt-type keep` 可保持原类型；安装器同步更新主/备 GPT 表与两份头部 CRC。
- 目标分区至少 1 GiB；写入前擦除该分区原内容。只写目标分区和分区类型字段，不改引导代码和其他分区。

示例：

```bash
# MBR 主分区
python3 tools/install_partition.py --disk disk.raw --partition 3
python3 tools/install_partition.py --disk disk.raw --partition 3 --type 0x06 --write

# GPT 分区：自动设为 ESP，更新主/备 GPT 和 CRC
python3 tools/install_partition.py --disk gpt-disk.raw --partition 3 --write
```

## 4. 分区模式行为

- 内核串口打印 `disk: partition install mode (relative LBA base applied)`。
- 分区模式下 `disk` 命令拒绝调整分区大小。
- 自更新只改该分区尾部相对 LBA `2095104` 起的内核区，以及分区引导扇区的内核扇区数字段；不修改 `C:` 文件区。
- 分区内 `mkdir` 创建的目录在重启后保留；本地 HTTP 自更新测试成功写入 652 扇区内核并更新 VBR 计数字段。

## 5. 已验证范围

QEMU / OVMF x64 回归结果：

- BIOS 链式加载 MBR 分区 VBR：进入桌面，串口显示分区模式，`ver` / `dir` 正常；
- UEFI 启动 MBR 分区：进入桌面，`C:/D:` 挂载正常；
- UEFI 启动 GPT 分区：进入桌面，`C:/D:` 挂载正常；
- 独立 `mini-os.raw` 的 BIOS 与 UEFI 启动均回归通过，未误入分区模式；
- 分区模式文件写入持久化，本地 HTTP 自更新成功。

## 6. 已知限制与未实测项

- Secure Boot 未签名，UEFI 启动需要关闭 Secure Boot。
- MBR 扩展/逻辑分区不支持。
- GPT 分区起始 LBA 必须小于 2^32（BIOS VBR 使用 32 位 LBA）。
- 传统 MBR 引导代码不能直接解析 GPT；GPT BIOS 场景需要 GRUB 等 GPT-aware 引导器链式加载分区 VBR。
- Windows 真实 `\\.\PhysicalDriveN` 写入权限、卷占用兼容性未在本环境实测；建议在 Linux/PE 环境操作并先备份分区表。
- 部分 UEFI 固件可能强制只识别 GPT ESP；当前 OVMF 已验证 MBR 分区与 GPT 分区均可启动。
