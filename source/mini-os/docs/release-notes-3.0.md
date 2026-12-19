# MiniOS 3.0 发布说明

版本号：`3.0`（正式版，2026-12-19）
基线：v2.4（联网自更新、中英文切换、五笔输入、BAT 解释器、编辑器、鼠标）

这一版集中在四件事：**内核搬家、把 `cc` 从"算数玩具"升级成能写结构体/指针/数组/动态内存的 C 子集解释器、再补齐标准库 + 文件 IO + 编译成字节码 bin，以及把 MicroPython 1.30.0 移植成外部应用 `PY.BIN`（能交互、能 import、能在任意子目录读写文件、支持 double 浮点与 `%` 格式化）**。

> 本轮（开发版收尾）一口气补齐了：`do-while`、`switch`、字符常量、`unsigned`、对象式 `#define` 宏、数组参数、函数指针数组；字符串/内存/转换/随机/格式化库；FAT12 文件 IO；内置标准头文件；`printf` 的 `%u %o %e %g %ld`；以及 `cc -c` 把源码编译成 `MOSCCBIN` 字节码容器，之后用 `cc x.bin` 或 `app x.bin` 脱离源码运行。24 个旧示例全部回归通过，新增 `FEAT.C / STRLIB.C / FILEIO.C / BINDEMO.C` 四个演示。

## 1. 内核搬到 1 MB 之上

v2.x 的内核被压在显存下方，注释里那句 "Deliberately missing" 就是空间不够留下的疤。
v3.0 把内核链接到 `0x100000`，上限 `0x200000`，应用装载区 `0x340000`。
现在内核尾部还有约 100 KB 余量，写新功能不用再抠字节。

## 2. 外部应用加载器

应用编译成裸二进制 `*.BIN`，放进 D 盘，用 `run NAME` 启动。
内核提供一组 syscall（打印、读串口、文件、退出），应用跑在独立栈上，
退出后回到 shell，崩了也只杀掉自己。

## 3. `cc` 支持 `#include` 与内置标准头

- `#include "MYLIB.H"`：在当前目录找自己的头文件，可嵌套三层（`USEH.C` 演示）。
- `#include <stdio.h>` 等尖括号头文件：磁盘上找不到时用内核内置的兜底头，
  目前内置 `STDIO.H / STRING.H / STDLIB.H / CTYPE.H / STDINT.H / STDBOOL.H / LIMITS.H`，
  只放宏、typedef 和常量（如 `NULL`、`bool/true/false`、`INT_MIN`），
  函数由解释器按名内置分发，不需要在磁盘上放这些头文件。
- `#define NAME 替换文本` 对象式宏在预处理阶段展开，`#include` 和宏都会烘焙进编译出的 bin。

## 4. `double` 与一维数组

- 值模型从"一个 int 槽"改成"double + 类型标记"，`int` 也走 double，2^53 内不丢精度
- `7 / 2` 得 3，`7.0 / 2.0` 得 3.500000，混合运算按 C 规则提升
- `int a[10];` `double d[4];`，元素存在共享池里，函数返回整块归还

## 5. 变长数组

`int a[n];`、`double b[n * 2 + 1];` 都可以，维度是运行时求值的整数表达式。
循环体里每次声明都算新的一块，递归调用互不干扰。

## 6. 指针

```c
int x = 41;
int *p = &x;
*p = *p + 1;
int q[4];
q[2] = 20;
printf("%d\n", *(q + 3));
```

- `&` 取地址、`*` 解引用，`p + n` 按元素大小自动缩放
- 支持多级指针（`int **pp = &p;`、`***ppp`）和指针数组（`int *tbl[2];`）
- 数组名当表达式用时退化成指向首元素的指针
- 指针可以和整数 0 比较，解引用空指针会报 `dereference of a null pointer` 并带行号，不会把内核带崩

## 7. 结构体

```c
struct point { int x; int y; };
struct box { struct point lo; struct point hi; };

struct point p;
p.x = 3;
struct box b;
b->hi.y = 40;     /* -> 等价于 (*b).hi.y */
```

- 支持嵌套结构体、结构体指针、`->`、结构体整体赋值（按字节拷贝）
- 结构体可以当函数参数，也可以当返回值；返回时按字节复制到一块轮转的返回区，
  所以 `struct point p = make(3, 4);` 和 `make(5, 6).x` 都能用
- `sizeof(struct point)` 在编译期就能算出，`sizeof` 也可以套在变量或表达式上

## 8. `malloc` / `free`

```c
int *p = malloc(10 * sizeof(int));
p[4] = 16;
free(p);
```

- 首次适配的堆，块头 8 字节（大小 + 占用标记），空闲块相邻合并
- 堆区在内核内存池里单独划出 64 KB，不会和静态区、栈区打架

## 9. 多维数组

```c
int m[3][4];
m[2][3] = 23;
double grid[2][2];
grid[1][1] = 2.5;
```

- 最多三维，每层下标都会做越界检查
- `sizeof(m)` 得到整块大小（48 字节），不是行指针大小

## 10. 初始化列表

```c
int a[5] = {1, 2, 3};        /* 剩下两个是 0 */
int m[2][3] = {{1, 2, 3}, {4, 5, 6}};
struct point p = {3, 4};
```

嵌套花括号会被递归摊平后按顺序填，没写到的位置清零。

## 11. typedef、数学库与 %p

- `typedef`：基本类型、指针、结构体别名都支持，`typedef struct point { ... } Point;`
  可以同时定义结构体和别名；函数体内也能写
- `#include "MATH.H"` 后可用内置数学函数：`sqrt / pow / fabs / floor / ceil /
  exp / log / sin / cos / abs`，纯 C 实现，不依赖 libm
- `printf("%p", p)` 输出 `0x` 加 8 位十六进制地址

## 12. 枚举、共用体、位域与函数指针

- `enum`：顶层和函数内都能定义，自动递增，支持 `= 常量` 指定初值，
  枚举常量可直接当 `int` 用
- `union`：字段共享存储，`sizeof` 取最大字段，初始化只填第一个字段
- 位域：`int a : 3;` 打包进 4 字节单元，跨 32 位自动开新单元；有符号处理，
  超宽截断、读取符号扩展，`sizeof` 反映实际打包大小
- 函数指针：`int (*fp)(int, int);` 声明、`fp = add;` 赋值、`fp(3,4)` 调用、
  声明时初始化都支持；同时支持 `int main(void)` 无参写法
- 预置示例：`ENUM.C`、`UNION.C`、`BITFIELD.C`、`FUNCPTR.C`

## 13. 控制流、字符常量、unsigned 与宏

- `do { ... } while (cond);`：先执行后判断
- `switch (x) { case 1: ...; break; default: ...; }`：`case` 之间靠 `break` 穿透
- 字符常量 `'A'`、`'\n'`、`'\0'`、`'\x41'`，按 ASCII 整数处理
- `unsigned int` 与 `%u`：无符号除法/取模，`%o` 输出八进制、`%x` 十六进制
- 对象式宏 `#define PI 314`、`#define GREET "hi"`：预处理阶段展开，支持同名覆盖与简单嵌套
- 预置示例：`FEAT.C`

## 14. 数组参数与函数指针数组

```c
int sum_arr(int a[], int n) { ... }      /* 数组形参退化为指针 */
int (*fps[2])(int);                       /* 函数指针数组 */
fps[0] = add2;
printf("%d\n", fps[0](3));                /* 下标 + 调用 */
```

## 15. 字符串 / 内存 / 转换 / 随机 / 格式化库

- 字符串：`strlen strcpy strncpy strcat strncat strcmp strncmp strchr`
- 内存：`memcpy memmove`（支持重叠）`memset memcmp`
- 转换：`atoi`（跳过空白、支持负号）、`atof`（支持小数与 `e` 指数）
- 随机：`rand` / `srand`（LCG 伪随机）
- 格式化：`sprintf` / `snprintf` 输出到字符数组，`snprintf` 按容量截断并补 `\0`
- 堆：`calloc`（清零）、`realloc`（保留原内容），配合 `malloc/free`
- 字符分类：`isdigit isalpha isalnum toupper tolower`
- 预置示例：`STRLIB.C`

## 16. FAT12 文件 IO

```c
FILE *f = fopen("CCIO.TXT", "w");
fputs("Hello file IO!\n", f);
fputc('X', f);
fclose(f);
f = fopen("CCIO.TXT", "r");
n = fread(buf, 1, 127, f);     /* 返回完整元素数 */
```

- `fopen/fclose`（`"r"` 读、`"w"` 写截断、`"a"` 追加）
- `fread/fwrite`、`fgets/fputs/fputc`、`feof`、`ftell`、`fseek`（`SEEK_SET/CUR/END`）、`rewind`
- 直接读写 C 盘 FAT12 文件，写操作即时落盘；预置示例 `FILEIO.C`（写 → 读回 → 逐行读）

## 17. printf 格式补全与 char 字节模型

- 新增转换符：`%u`（无符号十进制）、`%o`（八进制）、`%e`（科学计数）、`%g`（自动定点/科学并去掉尾零）
- 支持长度修饰：`%ld %lu %lx %hd` 等（本解释器 int 即 32 位，修饰符主要用于兼容写法）
- `%s` 现在同时支持字符串字面量和 `char` 数组/指针（旧版只支持字面量）
- **`char` 现在是真正的 1 字节类型**：`sizeof(char)==1`，`char buf[N]` 占 N 字节，
  数组下标与 `char*` 指针运算按字节步进；`unsigned char` 零扩展、普通 `char` 符号扩展。
  这让字符串、文件缓冲和后续图片/字节转换有了正确的字节模型。预置示例 `CHAR.C`

## 18. 编译成字节码 bin（`cc -c`）

```text
cc -c BINDEMO.C BINDEMO.BIN     # 预处理(include/define 烘焙) → 解析 → 序列化
cc BINDEMO.BIN                  # 识别魔数后反序列化并直接运行，不需要源码
app BINDEMO.BIN                 # 外部应用加载器同样能运行
```

- 产物是 `MOSCCBIN` 魔数开头的 **MiniOS 专用字节码容器**，由内核里的 `cc` 解释器执行
- **它不是 x86 机器码，也不是 Windows `.exe`，不能在 MiniOS 以外的系统运行**；
  真正的原生机器码编译器后端是另一个大工程，本版不做
- 好处：源码编译一次，可拷到同内核的 U 盘/磁盘，用 `cc x.bin` 或 `app x.bin` 脱离源码运行
- 预置示例 `BINDEMO.C`，编译产物约 4 KB（动态长度，只打包实际用到的表项；复杂程序如 `EDGE2.C` 约 28 KB）

## 19. 已知限制

- 字面量按 32 位有符号整数解析，不支持 `u/U` 后缀，超过 2^31 的字面量会回绕；请用小数值或 `unsigned` 变量运算
- 函数指针只记录函数入口，不记录返回类型；通过指针调用时按 int 返回值处理
- 位域只支持 `int` 类型，不支持 `unsigned`/`long` 位域和跨单元拆分
- 结构体字段按 4 字节对齐起始，连续的 `char` 字段之间会有填充（不影响读写正确性，只影响 `sizeof` 紧凑度）
- `MOSCCBIN` 是解释器字节码，不是原生可执行文件；`cc -c` 产物只能在 MiniOS 上运行
- 内置标准头只放宏/typedef/常量，函数仍由解释器按名内置分发（不需要在磁盘上放头文件）
- `%-` 左对齐标志目前会被解析但暂未生效，输出仍按右对齐（数据正确，仅排版不同）
- `fseek` 暂不支持对 `"w"/"a"` 写模式打开的文件随机定位（流式写入器只支持顺序写/追加）
- `%f/%g` 对整数部分超过 4294967295 的 double 会按 32 位回绕；常规数值范围不受影响
- `cc -c` 字节码快照格式为 v2，旧版（v1）生成的 `.BIN` 会被明确拒绝，需用当前版本重新 `cc -c`

## 20. 升级方式

Hyper-V 用新的 VHDX 覆盖同名虚拟硬盘即可，C 盘里的程序和文档保留。
联网的机器开机会自动检查更新，提示后按 `Y` 下载新内核并重启。

## 21. 开发版收尾：系统找茬修复清单

功能补齐后，对 `cc` 解释器和 FAT12 文件系统做了一轮静态审查 + 边界用例实测
（新增 `EDGE2.C / EDGE3.C / EDGE5.C / DZ.C / OV.C / OVM.C`，18 个预置程序全量回归 bad=0），
确认并修复了以下真实缺陷，每一项都先在 QEMU 里复现、再改、再回归：

**指针 / 数组（会算错结果）**

1. 数组名没有退化成指针：`char m[16]; m+2` 被当成 `int*` 按 4 字节步进，导致 `memmove`
   重叠拷贝等按字节操作错位（错误输出 `abcdefghabcd`，正确应为 `ababcdgh`）。新增
   `type_decay()`，二元运算前对数组操作数退化到元素指针。
2. `strchr("hello",'l')` 原来拒绝字符串字面量（只认指针），返回 0 后解引用报错；
   现在把字面量复制进堆再返回可解引用的 `char*`。
3. `puts` 原来只认字符串字面量，`char` 数组走 else 被打印成地址；现在统一按 C 字符串输出。

**格式化输出**

4. 负数宽度对齐错误：`printf("%5d", -123)` 曾输出 `- 123`（负号被算进填充），改为先算符号位
   再填充，`%05d` 正确输出 `-0123`。
5. `%.3s` 的精度被忽略（`%s` 没用精度，默认 6 还会误伤）；现在 `%s` 按精度截断。
6. `%g` 把精度当成"小数位数"，与 C 标准的"有效数字位数"不符；重写为有效数字语义，
   `%.6g` 对 `12345.678` 得 `12345.7`，`%.2g` 得 `1.2e+04`。
7. `%.0g` 被错误重置成 6 位有效数字；标准规定精度 0 按 1 位处理，现输出 `1e+02`。
8. `%f` 精度为 0 时仍打印小数点（`1.`），改为无小数位时不输出点号。
9. 对 `INT_MIN` 取负在 C 里是有符号溢出（UB），改为安全绝对值，`%d` 正确输出 `-2147483648`。

**整数安全（会触发 CPU 异常 / 重启）**

10. `INT_MIN / -1`、`INT_MIN % -1` 会触发 x86 `idiv` 溢出异常，裸机没有异常处理会直接重启；
    在除法/取模的 4 个入口（解释器求值与内置运算）统一拦截并报 `integer division overflow`，
    shell 存活、可继续运行其它程序；除零同样被捕获。

**文件系统**

11. `fopen("a")` 追加模式原来和 `"w"` 一样先释放旧簇链，实际是清空文件；新增
    `fat_writer_open_append()`：不释放旧链，沿 FAT 走到末簇，读回最后一个不满扇区，从文件末尾
    续写，`ftell` 与跨扇区边界均正确（`EDGE3.C` 的 T1–T6 覆盖跨扇区追加）。

**容量与字节码**

12. 每函数局部变量上限 16 偏小（19 个局部变量的程序直接编译失败），扩到 32；字符串字面量表
    32 槽会环形覆盖，扩到 96 并在写满时明确报错（不再静默覆盖）。
13. 扩容后 `cc -c` 把整张静态表全量序列化，快照超过 shell 的 112 KB 缓冲，报
    `bytecode image too large`，字节码闭环失效。改为**只序列化实际使用的表项前缀**（动态长度），
    快照版本升到 2：`BINDEMO.BIN` 约 4 KB、复杂的 `EDGE2.BIN` 约 28 KB，`cc x.BIN` 与
    `app x.BIN` 往返一致。旧版 v1 字节码会被明确拒绝，需用新版重新 `cc -c`。

> 本轮只改被证实有问题的代码，没有为了"看起来修得多"而动未复现的逻辑。

## 22. MicroPython 移植：在 MiniOS 里跑 Python（2026-12-16）

这一版把 **MicroPython 1.30.0**（commit `52a96d3`）移植成了外部应用 `PY.BIN`（约 112 KB / 114188 字节，含 double 浮点，已打进 C 盘镜像）。它不是 CPython，而是为裸机/单片机设计的精简 Python，所以能在没有 libc、没有进程调度的 MiniOS 上跑。

**怎么启动**

```text
app PY.BIN              # 进交互式 REPL（行编辑、退格、上下键历史）
app PY.BIN TEST.PY      # 直接跑 C 盘上的脚本
```

**现在能做什么（QEMU 实测）**

- 完整的 `for/while/if`、递归、`dict/list/字符串`、推导式、切片、`enumerate`、`min/max/sum/range`、异常回溯；
- 中文源码和中文输出（`len("你好")==2`，打开了 Unicode 字符串支持）；
- `open()` 读写 C 盘文件（文本模式返回 `str`，`rb` 模式返回 `bytes`），`import` 直接加载 C 盘上的 `.PY` 模块；
- `os` 模块：`listdir / stat / mkdir / remove / rmdir`，并且**支持任意已存在的子目录路径**，例如 `open("DIR1/SUB/A.TXT","w")`、`os.listdir("DIR1/SUB")`、`os.mkdir("DIR1/SUB")`；
- REPL 键盘输入已接通（阻塞读键 syscall 0x11 + 行编辑）。

**本轮修掉的两个真实 bug（都先在 QEMU 复现、再改、再回归）**

1. 预置演示目录 `DIR` 用 `os.listdir("DIR")` 返回空、但 `open("DIR/NOTE.TXT").read()` 正常。按名查找不依赖枚举，所以读得到、列不出。根因是三层叠加：打包脚本把 `.`/`..` 目录项写成了空格（不符合 FAT 规范）→ 内核枚举吐出一个空行 → Python 解析到空行就提前结束、丢掉后面的 `NOTE.TXT`。三层都修后，`os.listdir("DIR")` 正确返回 `['NOTE.TXT']`。
2. 连续写多个文件时，第二个 `open("w")` 报 `OSError: 5`。原因是内核写句柄是全局单例、Python 又没开 GC 终结器，不手动 `close()` 时旧句柄一直占着。现在打开新文件会自动 flush/关闭旧文件，app 退出时没关的文件也按“保存”处理；故意不 close 连续写三个文件的回归用例全部能读回。

干净镜像上的端到端回归 **9/9 通过**（预置 DIR 枚举、多级目录读写、stat、不 close 连续写、整棵删除）；另外做了开机冒烟：`cd dir` 后 `dir` 正确列出 `.`、`..`、`NOTE.TXT 29 bytes`，无空行、无读取失败。

**已知限制（实话实说）**

- **浮点已支持**（2026-12-16 收尾，详见第 23 节）：`3.14`、`round`、`%` 取模、`%.2f` 格式化、`inf/nan`、`1e200` 量级全部 QEMU 实测通过（37/37）。`math` 模块（`sin/cos/exp/log` 等）尚未打开。
- **没有网络**：`socket`/`urequests` 没编进来；联网仍走内核的 `update`/`ai`，缺的是 Python 侧 socket 适配层。
- **Python 侧没有当前工作目录**：所有路径都按 C 盘根解析（`open("A.TXT")` 实际是 `/A.TXT`）；内核 syscall 本身支持相对路径和 `.`/`..`，但 Python 总传绝对路径，暂未实现 `chdir`。
- **文件名仍是 FAT12 的 8.3 限制**（主名 8、扩展名 3，超长截断，不生成 `~1` 短名）；`os.mkdir("A/B")` 要求 `A` 已存在（没有递归 `makedirs`），`rmdir` 只能删空目录。
- **写句柄全局单例**：顺序写多个文件没问题（开新的会自动关旧的），但不能同时交错写两个文件。
- **镜像的 FAT 表是 MiniOS 自洽的非标准紧凑布局**（内核和打包脚本都用 `cluster*3` 偏移，标准 FAT12 是 `cluster*3//2`）。MiniOS 内部读写、多簇大文件（PY.BIN 112 KB、HZK16 261 KB）都正常；代价是生成的 `c.img` 不能被 Windows/Linux 的标准 FAT 工具直接挂载。若以后需要外部挂载，要把内核和打包脚本一起改成标准布局并全量回归。
- 脚本上限 24 KB，REPL 行缓冲 128 字节；`import` 的模块也受同样的文件大小约束。

**后续路线图（按优先级）**：① ~~打开 `3.14` 浮点~~ **已完成（2026-12-16，见第 23 节）**；② 补 C 标准库（`math` 模块等，可复用已链好的静态 libm）；③ 网络 socket 适配层；④ 可选：模拟 CPython 环境加载纯 Python 外部库（真实 pip 不可行，因为没有 CPython ABI、没有 C 扩展加载能力）。

> 详细实现与排障过程见仓库 `README.md` 第 26 节；MicroPython 端口源码在与 `mini-os/` 平级的 `mp-port/`（不进本交付包，按 README 26.5 自行 clone MicroPython 1.30.0 后构建）。


## 23. MicroPython 浮点支持：`3.14` 打通（2026-12-16）

上一版 `PY.BIN` 为了绕开缺失的 32 位软浮点库，把浮点关了，`3.14` 直接报错。这一版把硬件 x87 浮点和 32 位静态数学库接了进来，`PY.BIN` 从 105080 字节增到 **114188 字节（约 112 KB）**，QEMU 端到端 **37 项测试全部通过（`37 passed, 0 failed`）**。

**实测覆盖**：浮点字面量与四则运算、`0.1+0.2` 的 IEEE754 误差、`**` 幂（`2**0.5`、`2**-1`）、`round/int/float/str/abs` 转换、`%` 取模（含负数 `−10.5 % 3.0 = 1.5`）、`"%.2f" % 3.14159` 与 `"%.3f"` 格式化、`inf/nan`（`nan != nan`、`inf-inf` 得 NaN）、除零抛 `ZeroDivisionError`（`1.0/0.0` 与 `0.0/0.0` 都抛，Python 语义下后者不是 NaN）、`1e200`/`1e-200` 量级不溢出/不下溢。

**怎么打通的（都是裸机链接的真实坑）**

- 编译选项 `-mno-80387` 改为 `-mfpmath=387`，直接发 x87 指令；启动最前面 `fninit` 复位 FPU 控制字（异常全掩码、就近舍入），让除零得到 Inf 而不是硬件异常重启。
- 重装 `gcc-multilib` + `libc6-dev-i386`，静态链接 32 位 `libm.a` + `libgcc.a`（不能用 `/usr/lib32` 里的动态 `.so` 链接脚本）；不链完整 `libc.a`，避免拖入 TLS、`_Unwind_Resume`、`pthread` 等裸机没有的符号，缺的在 `mp-port/lib/float_compat.c` 用 IEEE754 位操作和桩函数补齐。
- glibc 的 `fmod/pow` 包装器依赖线程局部 `errno`（`%fs` TLS），裸机没有；改用强符号直接调 `__ieee754_fmod/__ieee754_pow` 核心绕过。
- 自写的 `math.h` 漏声明 `fmod/round/copysign` 等函数，`-nostdinc` 下被隐式当成“返回 int”，而 double 实际从 x87 `ST(0)` 返回，调用方从 EAX 取到垃圾值（`round(3.7)` 曾得到 `3552001`）；补全完整 C99 double 原型后恢复。
- MINIMUM 编译档默认关闭字符串 `%` 运算符，在 `mpconfigport.h` 显式打开 `MICROPY_PY_BUILTINS_STR_OP_MODULO`，`"%.2f" % x` 才可用。
- 云沙箱会在会话间重建、清空系统盘，已把三个 32 位静态库持久化到 `mp-port/toolchain-i386/`，`Makefile` 优先使用，重建后无需再装 multilib。

测试脚本只在构建时预置进 C 盘、跑完即从镜像移除，**不进交付包**；交付的干净镜像里 `dir` 能看到 `PY.BIN 114188 bytes`，且不含任何临时测试文件。截图见 `mini-os/shots/py-float.png`（37 项 PASS 汇总）与 `py-final-clean.png`（干净镜像根目录列表）。

**仍未做**：`math` 模块（`sin/cos/exp/log/atan2` 等）尚未打开，但静态 `libm.a` 已链好、`math.h` 原型已补全，下一步开 `MICROPY_PY_MATH` 即可；网络 socket 适配层、纯 Python 库加载仍在路线图后面。

---

## 24. 正式版追加：局域网文字聊天 `chat`（UDP 51515）

在 shell 里输入 `chat`（或在桌面点击聊天图标 / 按快捷键）打开内置的局域网文字聊天：

- 传输：UDP 端口 **51515**，源端口也必须是 51515；二进制帧 `"MCHT" + type + pad + seq(BE16) + len(BE16) + pad2 + data`，`type` 为 1 HELLO / 2 MSG / 3 ACK，消息体 UTF-8，单条最多 **120 字节**（按字符边界截断）。
- 配对：双方各自输入**对方**的 IPv4 / IPv6 链路本地地址（输入框只接受 0-9 a-f : .，`D` 键触发一次 DHCP），等待期每 500 ms 发一次 HELLO，收到来自所填对端地址、源端口 51515 的合法包即配对；配对后每 2 s 发一次 HELLO 保活。
- 可靠：MSG 带 16 位序号，8 格去重窗口，对端回 ACK；未确认的消息每 500 ms 重传，最多 6 次。
- 纯文字，**不支持传文件**。
- 界面已按语言设置本地化：中文模式下标题、本机地址、输入提示、等待/已配对/已送达/发送失败等状态栏、日志前缀（我：/ 对方：）全部为中文；英文模式仍显示英文。
- 同一套协议有跨端客户端（独立目录 `chat-portable/`，v1.0 发布版）：Windows 单文件 exe、Android APK、Linux 终端版。已实测 MiniOS(QEMU) ↔ Windows exe（wine）以及 MiniOS(QEMU) ↔ 云主机 chat_linux（经 frp 公网 UDP 隧道）双向收发与“已送达”回执。

## 25. 1 GB 磁盘镜像：FAT16 C: / D:

- 磁盘从 16 MiB 扩大到 **1 GiB**：C: 为 FAT16（约 1017 MiB、32 KiB 簇、128 扇区 FAT×2、512 项根目录），D: 6 MiB，同样使用固定 FAT16 几何。
- 新增 `src/diskmgr.c`：在保留文件的前提下伸缩 C:/D: 分区（只改 BPB 总扇区数并搬移 D: 的起始 LBA），给内核（链接到 1 MB 以上）、`cc` 与 `PY.BIN`（112 KB）留出足够空间。
- 新镜像同样支持 BIOS INT 13h 路径与 ATA PIO 路径读写，`make` 直接产出 `mini-os.raw` 与 `MiniOS-v3.0.vhdx`。

## 26. tulip 网卡驱动：修复 Hyper-V 真机上 TX 偶发卡死

- 真机（Hyper-V 模拟的 DEC 21140）偶发在发送描述符仍被 NIC 占用时挂住，此后的每次发送都在等待中静默失败。现在 `tulip.c` 检测到这种状态会用软复位重新初始化控制器（`tl_hw_init()`：重编程收发环、重新发 setup 帧），并可通过串口输出 CSR5/CSR6/两枚 Tx 描述符的现场用于排查。
- CSR6 补上 21143 的“必须为 1”位（bit25），同时保留 HP 位；PCI BAR 仍同时兼容 I/O 与内存两种映射。

## 27. 版本与升级

- `ver` 显示 `3.0`；关于窗口显示 `MiniOS 3.0 Desktop`。
- 开机自动检查更新读取仓库根目录的 `update.txt`（`latest` 字段现为 `3.0`）。
- 发布包 `mini-os-v3.0.zip` 内容：`kernel.bin`、`mini-os-v3.0.raw`（1 GiB 原始镜像）、`MiniOS-v3.0.vhdx`、`README.md`、`README-发布说明.md`、`update.txt`、`Makefile` 以及 `src/`、`tools/` 完整源码。

## 28. 3.0 正式版：桌面与更新设置

- **开始菜单去掉 Windows 98 风格左侧竖条**：菜单改为纯菜单项（宽度 26→22 列），不再出现 “MiniOS 98” 字样；“关于/帮助” 里的 Win98 措辞改为 “MiniOS 3.0 桌面”。
- **开始 > 设置** 新增两项：
  - `开机自动检查更新：开 / 关`（英文界面 `Boot auto-update: ON / OFF`）：切换后写入 `C:\UPDATE.CFG`（`on` / `off`，默认开）。关掉后开机不再连 GitHub，只在启动日志打印一行 `update：开机自动检查更新已关闭（桌面“开始 > 设置”里可重新开启或立即检查）。`
  - `立即检查更新`：在桌面里直接触发与 `update` 命令相同的检查流程（多镜像、HTTPS、可自动下载并询问是否重启），结束后按任意键返回桌面。
- 实测（QEMU + QMP，`tools/test_v30_ui.py`）：菜单无竖条；切换后设置里显示 `OFF`，重启写入持久化生效（串口日志出现 `update: boot auto-check is OFF ...`），再切回显示 `ON`；中文模式下聊天界面全中文；`ver` 显示 `v3.0`；桌面“立即检查更新”跑通（`update: remote v2.4, local v3.0 / already up to date.`，随后返回桌面）。

## 29. 正式版修正：编辑器对中文（UTF-8）的删除与光标

- **问题**：C / Python / 文本编辑器此前按字节编辑，Backspace、Delete 每次只删 1 个字节，而拼音输入法提交的汉字是 3 字节 UTF-8；删一下只删掉三分之一，留下残缺序列，渲染时还会把后一个字符吞掉（例如删掉行首的“中”会连带吃掉后面的 `/`），保存后文件里也会留下坏字节。
- **修正**（`src/editor.c`）：Backspace / Delete 按完整 UTF-8 码点步进删除；左右方向键按码点移动；光标列按显示格数换算（汉字占 2 格、3 字节）；鼠标点击也按显示格映射回码点边界；光标不会停在多字节字符中间。同时把切换输入法时的英文提示 “Wubi IME on” 改成 “Pinyin IME on”。
- **实测**（QEMU + QMP）：在 `edit HELLO.C` 里开启拼音输入“中”，行首显示“中/* MiniOS…”；按一次 Backspace 整字删除、`/* MiniOS C demo…` 原样恢复，左/右方向键整字跳过；再输入并删除后 Ctrl+S 保存，磁盘上文件内容与原文逐字节一致（仅换行 CRLF→LF）。


## 30. UEFI 启动（2026-12-19）

- **新增 64 位 UEFI 加载器 `BOOTX64.EFI`**：`src/uefi/bootx64.c` / `efi.h` / `jump32.S` / `font8x16.h`，由 `make` 自动构建并通过 `make_fat12.py --efi` 写入 C: 的 `\EFI\BOOT\BOOTX64.EFI`。加载器扫描 `EFI_BLOCK_IO_PROTOCOL`，按 MBR `0x1B2` 的 `0xB07C` 标记与 `0x1B0` 的扇区数把 LBA1 起的 32 位内核加载到 `0x100000`（预留 `0x100000..0x800000`），通过 `ExitBootServices` 退出启动服务，恢复 VGA 文本模式、8×16 字体与 DAC 调色板，经自带 GDT 切回 32 位模式后跳入原内核；ACPI RSDP 通过 `0x7D00/0x7D04` 传给内核，`0x7D80=0xFF` 让内核走 ATA PIO。BIOS/MBR 启动路径不变。
- **UEFI 适配修复**：
  - `src/acpi.c`：优先使用 UEFI 传来的 ACPI RSDP；
  - `src/ime.c`：拼音/汉字/Unicode 数据从 `0x800000` 段上移到 `0x900000/0x980000/0x9D0000`，避免覆盖 OVMF 保留的 ACPI NVS；
  - `src/system.c`：修复关机候选列表把 DSDT 的 `SLP_TYP=0` 预先放入 tried 后又被去重跳过的问题，OVMF 下可正确写 `PM1a_CNT(0xB004)` 关机；
  - `src/kernel.c`：启动时把 PIT 通道 0 重编程为 65536 满周期，修复 OVMF 下 `ping` 和更新确认提示因 PIT 重装值不同而立即超时的问题；
  - `src/update.c`：`IMAGE_CAP` 160 KiB → 512 KiB，能容纳当前 `kernel.bin` 并完成自更新。
- **验证结果**：QEMU + OVMF x64（256 MiB）下进入桌面、鼠标键盘、Shell `ver`、`shutdown` 关机、拼音输入法、MicroPython `DESKTOP/HELLO.PY`、`cc HELLO.C`、tulip DHCP/`ping 10.0.2.2`、GitHub 更新检查均通过；本地 HTTP 自更新把 332956 字节测试内核写入成功（MBR 扇区数 649→651，C:/D: 分区未变）。BIOS 下同样回归通过。真实 Hyper-V 第二代未实测（需关闭 Secure Boot）。


## 31. 修正：鼠标光标扫过中文导致汉字变样

- **根因**：软件指针绘制/擦除走 `vga_put_char_at()`，该函数会清掉 VGA 属性 bit 3；中文模式下 bit 3 是汉字字库页（map 0 / map 4）选择位，导致扫过的半个汉字被切到错误字库并永久改字。
- **修正**：新增 `vga_write_cell_raw()`；`mouse_render()` 反色时保留 bit 3，`mouse_erase()` 用高位属性原样恢复；`vga_put_char_at()` 的 ASCII 行为不变。
- **验证**：中文 Shell 下指针扫过 80×23 全部文字单元后，对比 VGA 显存快照无任何文字单元变化（0 diffs），字库页 bit 3 单元数前后一致。
