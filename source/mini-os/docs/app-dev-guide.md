# MiniOS 应用开发指南（3.0 开发版）

v3.0 起，MiniOS 能把控制权交给磁盘上的独立程序。
这份文档讲清楚两件事：**怎么写**，以及**写完为什么会崩**。

> 先说结论：能不能"随便写个 C 就编成 BIN"？
> 能，但不是随手一敲就行。真正的限制不在语法，而在下面三处：
> 入口必须在镜像第一个字节、不能用 SSE/x87 指令、没有任何标准库。

---

## 0. 先选路：解释执行还是编译成 BIN

MiniOS 提供两条互不相通的路，选错了会白折腾。

| | 路 A：`cc` 解释执行 | 路 B：编译成 BIN 再 `app` |
|---|---|---|
| 输入 | `.C` 源文件，直接放在 C 盘 | `.BIN`，用 gcc / nasm 在电脑上编 |
| 命令 | `cc HELLO.C` | `app MYAPP.BIN` |
| 要编译吗 | 不要 | 要，必须先有 i686 工具链 |
| 能力上限 | `int` / `double`、多级指针、结构体/共用体/位域/枚举、函数指针、`typedef`、`malloc`、多维数组、初始化列表、`#include`、内置数学函数 | 完整的 C，能内联汇编、能直接操作端口和内存 |
| 出错后果 | 打印 `cc: ... (line N)`，内核不受影响 | 跑飞就重启机器（ring 0，没有内存保护） |
| 适合 | 算个数、打印、小算法 | 正经程序、画图、读写文件、以后的文件转换器 |

### 路 A2：`cc -c` 编译成 MOSCCBIN 字节码（不是原生机器码）

`cc -c SRC.C OUT.BIN` 会把源码预处理（`#include` / `#define` 烘焙进去）、解析后序列化成一个以 `MOSCCBIN` 魔数开头的容器。它有两种运行方式：

- `cc OUT.BIN`：cc 识别魔数后反序列化并解释执行，**不需要源码**；
- `app OUT.BIN`：外部应用加载器同样识别魔数，走 cc 解释器分支（不会把它当原生机器码跳转）。

**别和路 B 搞混**：

| | 路 A2：MOSCCBIN | 路 B：原生 BIN |
|---|---|---|
| 怎么来 | 内核里 `cc -c` | 电脑上 gcc / nasm 交叉编译 |
| 内容 | cc 语法树与静态表的序列化字节码 | x86 机器指令 |
| 谁执行 | 内核里的 cc 解释器 | CPU 直接执行 |
| 能在 Windows / 别的系统跑吗 | 不能，只能在 MiniOS 上 | 不能（裸机无 OS），但它是真机器码 |
| 速度 | 解释执行，较慢 | 原生，最快 |
| 体积 | 按实际表项动态打包，小例子约 4 KB（复杂程序约 28 KB） | 很小 |

所以 `cc -c` 产出的 `.BIN` **不是**路 B 那种可以直接跳转的原生程序，它只是"编译过、能脱离源码"的 cc 程序。`app` 对两种 bin 都接受，但按魔数分流：`MOSCCBIN` 走解释器，其它内容才按原生机器码装载到 `0x340000` 跳转。

判断标准：**要极致速度、要内联汇编、要直接碰硬件，走 B；只想验证算法、写个小工具、或想把源码编译成可拷贝的字节码，走 A / A2。** 写错了 A/A2 只打印一行错误，B 跑飞要重启机器。

---

## 1. 应用在内存里的位置（背下来，出问题全靠它）

| 项目 | 值 | 说明 |
|---|---|---|
| 装载地址 | `0x340000` | 内核把 BIN 逐字节读到这里，然后**直接跳过去执行** |
| 栈顶 | `0x400000` | 独占栈，向下增长，最大 1 MB 空间 |
| 最大体积 | 256 KB | 超过就报 `app: file too large (limit 256 KB)` |
| 清零范围 | 镜像长度 + 16 KB | 只有这 16 KB 能当 `.bss` 用，别指望更大 |
| 文件名 | 8.3 大写 | `MYAPP.BIN` 可以，`my-long-name.bin` 不行 |
| 特权级 | ring 0 | 无内存隔离，写错地址就是重启 |

**"直接跳过去执行"是全文最关键的五个字。** 内核不知道 ELF 头、不知道符号表，
它只认一件事：`0x340000` 那一个字节必须是第一条要执行的指令。

---

## 2. 系统调用 ABI

应用和内核之间只有一扇门：`int 0x80`。

**约定**：`eax` = 功能号，`ebx` / `ecx` / `edx` / `esi` 依次是第 1～4 个参数，
返回值放回 `eax`。**负数是错误码**，应用侧按有符号 int 读。

| 号 | 名称 | 参数（ebx, ecx, edx, esi） | 返回 |
|----|------|--------------------------|------|
| 0x00 | ping | — | 魔数 `0x334D4F53`（字节 "MOS3"） |
| 0x01 | write | 指针, 长度 | 0 |
| 0x02 | exit | 退出码 | 不返回 |
| 0x03 | read_at | 文件名, 偏移, 缓冲, 长度 | 实际读到的字节数 |
| 0x04 | size | 文件名 | 文件大小，不存在返回 -1 |
| 0x05 | writer_open | 文件名 | 0 成功 |
| 0x06 | writer_write | 缓冲, 长度 | 0 成功 |
| 0x07 | writer_close | ok（1 保存 / 0 丢弃） | 0 成功 |
| 0x08 | cls | — | 0 |
| 0x09 | putc | 单个字节 | 0 |
| 0x0A | gfx_mode | 宽, 高 | 0 成功，-1 不支持 |
| 0x0B | gfx_pixel | x, y, RGB | 0 |
| 0x0C | gfx_clear | RGB | 0 |
| 0x0D | gfx_text | — | 0 |
| 0x0E | sleep | 毫秒 | 0 |

几个必须知道的行为：

- **`write` 按长度写，不认 `\0`。** 传几个字节就打几个字节，所以可以直接吐中文
  UTF-8（内核的显示层有 UTF-8 状态机）。换行要自己加 `\r\n`。
- **`read_at` 是四个参数**，第四个长度走 `esi`。这是个常见坑，只传三个参数时
  `esi` 是随机值，读出来要么是 0 字节要么直接失败。
- **`exit` 不返回。** 它会恢复内核栈直接从 `int 0x80` 里跳走，和普通函数调用完全不同。
  应用就算忘了调 `exit`，从入口 `ret` 掉也会被当成"正常退出、退出码 0"。
- **`gfx_*` 是 Bochs/QEMU 的 VBE 扩展**（32 位真彩色）。真机和 Hyper-V 上可用，
  某些虚拟显卡上 `gfx_mode` 会返回 -1，应用要自己处理这个失败。
- **`sleep` 是用 TSC 估算的**，标称 1 GHz，实际时长随 CPU 主频变化，只能当"大约等一会儿"。

---

## 3. 路 A：写 `.C` 用 `cc` 跑

不需要任何工具链，在 MiniOS 里用 `edit` 建文件，或者把 `.C` 拷进 C 盘就行。

```
C:/> cc MYPROG.C
```

`cc` 支持的范围（3.0 开发版）：

- 类型：`int`（`char` 当 int 用）、`double`、指针、结构体、共用体、枚举
- 数组：`int a[10];`、`double d[4];`、`int a[n];`，一维或最多三维
  （`int m[3][4];`），长度可以是任意整数表达式（执行到声明时才求值），
  总量不超过 4096 个元素；支持 `a[i]` 读写、`a[i]++`、`a[i] += 3`，
  每一层下标都查越界，报 `array index out of range`
- 初始化列表：`int a[5] = {1,2,3};`（其余为 0）、`int m[2][3] = {{1,2,3},{4,5,6}};`、
  `struct point p = {3,4};`
- 指针：`int *p = &x;`、`**pp`、`***ppp` 多级、`p + n`（按元素大小缩放）、
  数组名当指针用、指针数组 `int *tbl[2]`；可以和 0 比较，
  解引用空指针报 `dereference of a null pointer` 并带行号
- 结构体：`struct point { int x; int y; };`，支持嵌套、结构体指针、`->`、
  整体赋值、当函数参数、当函数返回值（`struct point f(...)`）；
  `sizeof(struct point)` 在编译期就能算出
- 共用体：`union data { int i; double d; char c; };`，字段共享存储，
  `sizeof` 取最大字段；初始化列表只填第一个字段
- 位域：`struct flags { int a : 3; int b : 5; };`，多个小字段打包进同一个
  4 字节单元，跨 32 位自动开新单元；按有符号整数处理，超宽截断、读取符号扩展，
  `sizeof` 反映实际打包大小
- 枚举：`enum color { RED, GREEN, BLUE };`，自动递增，可用 `= 10` 指定初值，
  枚举常量就是 `int`
- 函数指针：`int (*fp)(int, int);`，可先声明再赋值 `fp = add;`，也可声明时
  初始化 `int (*fp)(int,int) = add;`，用 `fp(3,4)` 调用；支持 `int main(void)`
  这种无参写法（`(void)`）
- `malloc` / `free`：真实的首次适配堆（64 KB），空闲块相邻合并
- 类型别名：`typedef int MyInt;`、`typedef int *PInt;`、
  `typedef struct point { ... } Point;`（顶层和函数内都可以）
- 数学函数：`#include "MATH.H"` 后可用 `sqrt/pow/fabs/floor/ceil/exp/log/sin/cos/abs`，
  全部内置，MATH.H 里不要写函数声明
- `printf` 支持 `%p`（输出 `0x00000000` 形式的指针地址）
- 运算符完整：`= += -= *= /= %=`、`?:`、`|| && | ^ &`、比较、移位、四则、`++ --`
- 算术按 C 规则提升：碰到 `double` 就走浮点；两边都是 `int` 时 `/` 整除、
  `%` 和位运算只接受整数
- 存进 `int` 变量的浮点会被截断（`int n = 3.99` → `3`）
- 语句：`if/else`、`while`、`for`、`break`、`continue`、`return`、复合块、两种注释
- 函数最多 6 个 int 参数（函数指针调用同样受限），支持递归，深度上限 24 层
- 输出：`printf`（`%d %x %c %s %f`，支持 `%5d`、`%.2f`、`%8.2f`）、`putchar`、`puts`
- `%f` 默认 6 位小数，打印前四舍五入；超过 1e15 打 `inf`
- **新增**：`#include "LIB.H"` 能把另一个源文件拼进来

### 3.1 拆成库用

C 盘预置了三个文件，可以直接对照：

`MYLIB.H`

```c
int square(int v) {
    return v * v;
}

int triple(int v) {
    return v * 3;
}
```

`USEH.C`

```c
#include "MYLIB.H"

int main() {
    int i;
    printf("including MYLIB.H worked\n");
    for (i = 1; i <= 5; i++) {
        printf("%d squared=%d tripled=%d\n", i, square(i), triple(i));
    }
    return 0;
}
```

```
C:/> cc USEH.C
including MYLIB.H worked
1 squared=1 tripled=3
2 squared=4 tripled=6
3 squared=9 tripled=9
4 squared=16 tripled=12
5 squared=25 tripled=15
```

库的规则：

- 库文件从**当前 FAT12 目录**读，不是从电脑上读
- 最多三层嵌套的 `#include`
- 单个库不超过 8 KB，展开后总长不超过 24 KB
- 库本身还是走解释器，限制和主程序一样（指针、结构体、`malloc` 都能用）
- 展开不认条件编译，没有 `#ifdef`、没有宏

---

## 4. 路 B：编译成 BIN

### 4.1 汇编版（最小例子）

`tools/apps/hello.asm` 是完整可跑的版本，骨架长这样：

```nasm
bits 32
org 0x340000              ; 必须和装载地址一致

start:
    mov eax, 0x00         ; ping，确认内核在线
    int 0x80
    cmp eax, 0x334D4F53
    jne .bad

    mov eax, 0x01         ; write(指针, 长度)
    mov ebx, banner
    mov ecx, banner_end - banner
    int 0x80

    mov eax, 0x02         ; exit(0)
    xor ebx, ebx
    int 0x80

.bad:
    ; 没连上内核，走这里
banner: db 'hello', 13, 10, 0
banner_end:
```

编译只有一步：

```
nasm -f bin -o MYAPP.BIN hello.asm
```

汇编路线没有隐藏坑，只要 `org 0x340000` 写对、入口放在文件最前面就行。

### 4.2 C 版（需要工具链）

`tools/apps/capp.c` 是完整可跑的版本。骨架：

```c
#define SYS_WRITE 1
#define SYS_EXIT  2

/* 三个参数以内的系统调用 */
static int sys4(int fn, unsigned a, unsigned b, unsigned c)
{
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(fn), "b"(a), "c"(b), "d"(c)
                     : "memory");
    return ret;
}

/* 四个参数的（read_at）额外用 ESI */
static int sys_read_at(unsigned name, unsigned offset, unsigned buf,
                       unsigned len)
{
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(3), "b"(name), "c"(offset), "d"(buf), "S"(len)
                     : "memory");
    return ret;
}

/* 没有 libc，gcc 有时仍会生成对这些函数的调用，得自己提供 */
void *memset(void *dst, int value, unsigned len) { /* ... */ }
void *memcpy(void *dst, const void *src, unsigned len) { /* ... */ }

/* 入口：名字必须是 _start，位置必须在镜像第一个字节 */
void _start(void)
{
    sys4(SYS_WRITE, (unsigned)"hello\r\n", 7, 0);
    /* 直接 return 就是退出，退出码 0 */
}
```

编译命令（**一条都不能少**）：

```
gcc -m32 -ffreestanding -nostdlib -fno-pic -fno-pie -no-pie \
    -mno-sse -mno-mmx -mno-80387 -Os -ffunction-sections \
    -Wl,--build-id=none -T apps.ld -o capp.elf capp.c
objcopy -O binary capp.elf MYAPP.BIN
```

每个参数为什么在这儿：

| 参数 | 作用 / 不加会怎样 |
|---|---|
| `-m32` | 必须出 32 位代码。不加会编成 x86-64，一分都跑不了 |
| `-ffreestanding -nostdlib` | 不链 libc。没有 `printf`、`malloc`，需要就自己写 |
| `-fno-pic -fno-pie -no-pie` | 关掉位置无关代码。加了 PIE 会生成 `.interp`、`.dynsym`、GOT 间接跳转，全都依赖动态链接器，裸机上没有 |
| `-mno-sse -mno-mmx -mno-80387` | **内核从来没开过 SSE 和 x87**，一条 `movss` 就是非法指令异常 |
| `-Os` | 体积优先，应用上限 256 KB |
| `-ffunction-sections` | 让每个函数单独成段，只有这样链接脚本才能把 `_start` 挑到最前面 |
| `-Wl,--build-id=none` | 不生成 build-id 段，省掉一段无用数据 |
| `-T apps.ld` | 用自定义链接脚本，把镜像钉在 `0x340000` |

`tools/apps/apps.ld` 的关键只有一行：

```ld
ENTRY(_start)
SECTIONS
{
    . = 0x340000;
    .text : {
        KEEP(*(.text._start))   /* 就是把 _start 顶到文件最前面 */
        *(.text*)
        *(.rodata*)
    }
    .data : { *(.data*) }
    .bss  : { *(.bss*) *(COMMON) }
}
```

**去掉 `KEEP(*(.text._start))` 会怎样？** 链接器按目标文件顺序排函数，
`_start` 很可能排在 `memset` 后面。内核照样跳到 `0x340000`，
于是从 `memset` 中间开始执行——屏幕吐出一串乱码，然后莫名其妙回到 shell。
这是本指南里最值得记住的一个 bug，因为它**不报错，只是行为诡异**。

不想手敲这么长，`make capp` 就是上面这两条命令（需要有 32 位 gcc）。

编完检查三件事：

```
objdump -d MYAPP.elf | sed -n '/<_start>:/,+3p'   # 地址必须是 0x340000
nm -u MYAPP.elf                                   # 不能有未定义符号
objdump -h MYAPP.elf                              # 不能出现 .interp / .dynsym
```

### 4.3 Windows 上怎么编

MiniOS 的 C 应用需要 **i686 目标**的 gcc，不是普通的 MinGW-w64 x86_64。

- 省事办法：装 WSL，`sudo apt install gcc-multilib`，命令和上面一字不差。
- 纯 Windows：`pacman`（MSYS2）里装 `mingw-w64-i686-gcc`，
  把命令里的 `gcc` 换成 `i686-w64-mingw32-gcc`，`objcopy` 换成
  `i686-w64-mingw32-objcopy`。
- 完全不想装：直接拿预编译好的 `CAPP.BIN` 用，把源码改完再找有工具链的环境编。

---

## 5. 崩了怎么查（现象 → 原因对照表）

| 现象 | 最可能的原因 |
|---|---|
| 屏幕上吐一串乱码，然后回到 `C:/>` | 入口不在镜像第一个字节。检查 `KEEP(*(.text._start))` 和 `-ffunction-sections` |
| 什么都没输出，直接回到 `C:/>` | `_start` 立刻返回了；或者 `app` 找到了文件但内容为空 |
| `TRAP 06` / `TRAP 0D` / 突然重启 | 用了 SSE / x87 指令，或访问了非法地址。检查 `-mno-sse -mno-mmx -mno-80387` |
| `app: file too large (limit 256 KB)` | 镜像超过 262144 字节，多半是把大数组当初始值写进去了 |
| `app: cannot open XXX.BIN` | 名字不是 8.3 大写，或者文件不在当前目录 |
| `read_at` 总是返回 0 或 -2 | 只传了三个参数。长度必须放 `esi` |
| 读文件出来是乱码但内容看起来"差不多" | 偏移算错了，或者把 `read_at` 的返回值当成了字符串长度以外的东西 |
| 打印中文变成问号或方块 | `write` 的长度按字节算，UTF-8 一个汉字是 3 字节，长度别按字数算 |
| `gfx_mode` 返回 -1 | 这台机器的显卡没有 Bochs VBE 扩展，退回文本模式输出即可 |
| 跑完之后画面卡在图形模式 | 忘了调 `gfx_text`。内核会在应用退出时兜底恢复，但自己调更保险 |

调试建议：**先用 `ping` 确认内核在线，再一行一行加输出**。
`int 0x80` 的返回值和 `write` 的即时输出是最靠谱的探针，
比盯着黑屏猜要快得多。

---

## 6. 把 BIN 送进 MiniOS

三条路，按方便程度排：

1. **挂载 VHDX**（最常用）：Windows 里右键 `MiniOS-v3.0.vhdx` → 挂载 →
   把 `MYAPP.BIN` 拷到 C 盘根目录 → 卸载 → 启动虚拟机 → `app MYAPP.BIN`。
2. **`wget`**：`wget https://某处/MYAPP.BIN MYAPP.BIN`，适合已经在网上的文件。
3. **参与构建**：把 `.asm` 放进 `tools/apps/`，加进 `Makefile` 的 `APP_BINS`，
   `make` 时自动打进 C 盘。这是官方示例 `HELLO.BIN` / `INFO.BIN` / `GFX.BIN` 的做法。

自己的电脑上想快速试，用 QEMU 比 Hyper-V 方便（改完镜像直接重启，不用反复挂载）：

```
qemu-system-i386 -m 64M -drive format=raw,file=build/mini-os.raw,if=ide,index=0
```

---

## 7. 现在能写什么、还写不了什么

**能写的**：文本处理、浮点数学（比如求平均数、算利率、开方迭代）、
一维数组能覆盖的算法（排序、查表、统计）、文件读写的工具、画图、
简单的游戏循环、把多个功能拼起来的小工具集。

**还写不了的**（不是应用的问题，是内核还没提供）：

- **读键盘**：没有输入系统调用，应用目前是"跑完就退"的一次性程序
- **网络**：`http` / `tls` 是内核内部的，没有开放给应用
- **多任务**：没有线程、没有抢占，应用独占 CPU 直到退出
- **文件列表**：没有"枚举目录"的调用，名字得写死
- **应用侧动态内存**：`cc` 里已经有 `malloc`，但那是解释器自己的堆；
  BIN 应用还没有堆管理接口，要用大缓冲就在 `.bss` 里开静态数组（不超过 16 KB）

这些都在后续版本的清单上。真要做 PNG→BMP 这类转换器，
最少还需要"读目录"和"更大的 .bss"，这两项是下一步优先补的。

---

## 8. 相关文件清单

| 文件 | 内容 |
|---|---|
| `src/app.h` | 系统调用表、内存常量的权威定义（有注释） |
| `src/app.c` | 系统调用的内核实现，行为有疑问时以它为准 |
| `src/app.asm` | 上下文切换的 12 行汇编 |
| `tools/apps/hello.asm` | 汇编示例：读文件 + 写文件 |
| `tools/apps/info.asm` | 汇编示例：查大小 + 十进制打印 |
| `tools/apps/gfx.asm` | 汇编示例：进图形模式画条纹再切回 |
| `tools/apps/capp.c` | C 示例：编译的循环 + 四个系统调用 |
| `tools/apps/apps.ld` | C 应用的链接脚本 |
| `Makefile` 的 `capp` 目标 | 有 i686 gcc 时 `make capp` 一键出 BIN |
| `src/cc.c` 的 `cc_run_pp` | `#include` 的实现 |
| `tools/qemu_app_test.py` | 无头自动化测试，改动后先跑它 |
## 命令行参数（v3.0 起）

`app NAME.BIN a b c` 里的 `a b c` 会传给应用：

| 号 | 调用 | 参数 | 返回 |
|---|---|---|---|
| `0x0F` | `argc()` | — | 参数个数 |
| `0x10` | `argv(i)` | `ebx = 下标` | `char *`，越界返回 0 |

C 写法：

```c
static u32 sys3(u32 fn, u32 a, u32 b, u32 c)
{
    u32 r;
    __asm__ volatile("int $0x80" : "=a"(r)
                     : "a"(fn), "b"(a), "c"(c ? (u32)c : 0) : "memory");
    return r;
}

int argc = (int)sys3(0x0F, 0, 0, 0);
const char *first = (const char *)sys3(0x10, 0, 0, 0);
```

指针指向内核的命令行缓冲区，应用返回前一直有效；应用不要去改它。
