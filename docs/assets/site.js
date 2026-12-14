(function(){
  "use strict";
  var reduceMotion = window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches;

  /* ---------- Hero 终端打字机动画 ---------- */
  var termBody = document.getElementById("termBody");
  var inputRow = termBody ? termBody.querySelector(".term-input") : null;
  var script = [
    {t:"out",  text:"MiniOS kernel started."},
    {t:"out",  text:"MiniOS 32-bit bare-metal shell v2.4"},
    {t:"dim",  text:"Type help for commands."},
    {t:"cmd",  text:"ver"},
    {t:"out",  text:"MiniOS 32-bit bare-metal shell v2.4"},
    {t:"cmd",  text:"dir"},
    {t:"out",  text:"README.TXT   108 bytes"},
    {t:"out",  text:"HELLO.TXT     35 bytes"},
    {t:"out",  text:"<DIR> DIR"},
    {t:"out",  text:"DEMO.BAT     394 bytes"},
    {t:"cmd",  text:"run demo.bat"},
    {t:"out",  text:"=== STAGE1 mkdir/write/dir ==="},
    {t:"out",  text:"Directory created: TESTDIR"},
    {t:"out",  text:"wrote 15 bytes to A.TXT"},
    {t:"cmd",  text:"rd TESTDIR"},
    {t:"err",  text:"rd: TESTDIR is not empty."},
    {t:"cmd",  text:"cd TESTDIR"},
    {t:"cmd",  text:"del A.TXT"},
    {t:"out",  text:"Deleted A.TXT"},
    {t:"cmd",  text:"cd .."},
    {t:"cmd",  text:"rd TESTDIR"},
    {t:"ok",   text:"Directory removed: TESTDIR"}
  ];
  var sleep = function(ms){ return new Promise(function(r){ setTimeout(r, ms); }); };

  function makeLine(item){
    var line = document.createElement("div");
    line.className = "t-line " + (item.t === "cmd" ? "cmd" : item.t);
    if(item.t === "cmd"){
      var p = document.createElement("span");
      p.className = "p";
      p.textContent = "C:/> ";
      var c = document.createElement("span");
      c.className = "t-cmd";
      line.appendChild(p);
      line.appendChild(c);
      return {el:line, textEl:c, full:item.text, type:"cmd"};
    }
    line.textContent = item.text;
    return {el:line, textEl:line, full:item.text, type:item.t};
  }

  async function play(){
    if(!termBody || !inputRow) return;
    // 清掉上一轮动画行（保留输入行）
    Array.prototype.slice.call(termBody.querySelectorAll(".t-line")).forEach(function(n){ n.remove(); });
    for(var i=0;i<script.length;i++){
      var item = script[i];
      var built = makeLine(item);
      termBody.insertBefore(built.el, inputRow);
      if(item.t === "cmd" && !reduceMotion){
        for(var k=0;k<item.text.length;k++){
          built.textEl.textContent = item.text.slice(0,k+1);
          await sleep(26);
        }
        built.el.classList.add("show");
        await sleep(200);
      }else{
        built.el.classList.add("show");
        await sleep(reduceMotion ? 0 : (item.t === "err" ? 260 : 110));
      }
    }
    if(!reduceMotion){
      await sleep(5200);
      play();
    }
  }
  if(reduceMotion){
    // 直接静态渲染全部行
    script.forEach(function(item){
      var built = makeLine(item);
      built.el.classList.add("show");
      termBody.insertBefore(built.el, inputRow);
    });
  }else{
    play();
  }

  /* ---------- 复制按钮 ---------- */
  document.querySelectorAll(".copy-btn").forEach(function(btn){
    btn.addEventListener("click", function(){
      var id = btn.getAttribute("data-copy");
      var target = id ? document.getElementById(id) : null;
      var text = target ? target.innerText : "";
      var done = function(){
        var old = btn.textContent;
        btn.textContent = (window.__miniLang && window.__miniLang.lang === "en") ? "Copied!" : "已复制";
        btn.classList.add("ok");
        setTimeout(function(){ btn.textContent = old; btn.classList.remove("ok"); }, 1600);
      };
      if(navigator.clipboard && navigator.clipboard.writeText){
        navigator.clipboard.writeText(text).then(done).catch(function(){ fallbackCopy(text, done); });
      }else{
        fallbackCopy(text, done);
      }
    });
  });
  function fallbackCopy(text, cb){
    var ta = document.createElement("textarea");
    ta.value = text; ta.style.position = "fixed"; ta.style.opacity = "0";
    document.body.appendChild(ta); ta.select();
    try{ document.execCommand("copy"); cb(); }catch(e){}
    document.body.removeChild(ta);
  }

  /* ---------- 截图灯箱 ---------- */
  var lb = document.getElementById("lightbox");
  var lbImg = document.getElementById("lbImg");
  var lbCap = document.getElementById("lbCap");
  var lbClose = document.getElementById("lbClose");
  document.querySelectorAll(".shot").forEach(function(fig){
    fig.addEventListener("click", function(){
      var img = fig.querySelector("img");
      var cap = fig.querySelector("figcaption");
      if(!img) return;
      lbImg.src = img.getAttribute("src");
      lbImg.alt = img.alt || "";
      lbCap.textContent = cap ? cap.innerText.replace(/\s+/g," ").trim() : "";
      lb.classList.add("open");
      document.body.style.overflow = "hidden";
    });
  });
  function closeLb(){ lb.classList.remove("open"); document.body.style.overflow = ""; lbImg.src = "data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7"; }
  lbClose.addEventListener("click", closeLb);
  lb.addEventListener("click", function(e){ if(e.target === lb) closeLb(); });
  document.addEventListener("keydown", function(e){ if(e.key === "Escape" && lb.classList.contains("open")) closeLb(); });

  /* 内容默认全部可见，不做滚动隐藏（保证截图 / SEO / 无 JS 均可读） */

  /* ---------- 导航高亮 ---------- */
  var navLinks = Array.prototype.slice.call(document.querySelectorAll("#navLinks a"));
  var sections = navLinks.map(function(a){ return document.querySelector(a.getAttribute("href")); }).filter(Boolean);
  if("IntersectionObserver" in window){
    var spy = new IntersectionObserver(function(entries){
      entries.forEach(function(en){
        if(en.isIntersecting){
          var id = "#" + en.target.id;
          navLinks.forEach(function(a){ a.classList.toggle("active", a.getAttribute("href") === id); });
        }
      });
    }, {rootMargin:"-45% 0px -50% 0px"});
    sections.forEach(function(s){ spy.observe(s); });
  }

  /* ---------- 回到顶部 ---------- */
  var toTop = document.getElementById("toTop");
  window.addEventListener("scroll", function(){
    toTop.classList.toggle("show", window.scrollY > 600);
  }, {passive:true});
  toTop.addEventListener("click", function(){ window.scrollTo({top:0, behavior: reduceMotion ? "auto" : "smooth"}); });
})();

;

/* 版本号以仓库 manifest.json 为准：同源 docs/manifest.json 优先，jsDelivr / raw 兜底，带超时 */
(function () {
  var SOURCES = [
    './manifest.json',
    'https://cdn.jsdelivr.net/gh/ceshidarui/MiniOS-Update@main/manifest.json',
    'https://raw.githubusercontent.com/ceshidarui/MiniOS-Update/main/manifest.json'
  ];
  var rel = null;
  function isEn(){ return document.documentElement.lang === 'en'; }
  function render(r){
    if(!r) return;
    var v = 'v' + r.version;
    var fname = r.file ? r.file.split('/').pop() : ('mini-os-v' + r.version + '.zip');
    document.querySelectorAll('.dl-ver').forEach(function(e){ e.textContent = v; });
    var btn = document.querySelector('#download .btn-primary');
    if (btn && r.file) {
      btn.href = r.file;
      var sp = btn.querySelector('span');
      if (sp) sp.textContent = (isEn() ? '↓ Download ' : '↓ 下载 ') + fname;
    }
    document.querySelectorAll('a[data-mirror]').forEach(function (a) {
      if (!r.file) return;
      var name = fname;
      if (a.dataset.mirror === 'ghfast') {
        a.href = 'https://ghfast.top/' + r.file;
        var g = a.querySelector('span');
        if (g) g.textContent = isEn() ? '↓ Mirror download (if github.com is blocked)' : '↓ 镜像下载（github.com 打不开时用这个）';
      } else {
        a.href = './' + name;
        var p = a.querySelector('span');
        if (p) p.textContent = isEn() ? '↓ Download from this site' : '↓ 本站下载';
      }
    });
    var sha = document.getElementById('shaText');
    if (sha && r.sha256) sha.textContent = r.sha256;
    var meta = document.querySelector('#download .dl-meta b');
    if (meta && r.size) meta.textContent = r.size.toLocaleString('en-US') + (isEn() ? ' bytes' : ' 字节');
  }
  async function load(){
    for (var i=0;i<SOURCES.length;i++){
      try {
        var ctrl = new AbortController();
        var to = setTimeout(function(){ try{ctrl.abort();}catch(e){} }, 6000);
        var resp = await fetch(SOURCES[i], {cache:'no-store', signal:ctrl.signal});
        clearTimeout(to);
        if (resp.ok) {
          var m = await resp.json();
          rel = (m.releases || [])[0];
          if (rel) { window.__miniRel = rel; render(rel); return; }
        }
      } catch(e) {}
    }
  }
  document.addEventListener('mini:langchange', function(){ if(rel) render(rel); });
  load();
})();

;

(function(){
  "use strict";
  var EXACT = {"特性": "Features", "截图": "Screenshots", "命令": "Command", "快速开始": "Quick Start", "下载": "Download", "更新日志": "Changelog", "没有 Linux，没有 libc，": "No Linux, no libc, ", "从零启动一个": "boot a ", "裸机操作系统": "bare-metal OS", "。": ".", "MiniOS 是一个面向 BIOS/MBR 与传统 PC 虚拟机的裸机实验系统：自己写 MBR、保护模式切换、256 项 IDT、VGA 文本输出、PS/2 键盘/鼠标轮询、ATA PIO 磁盘驱动和 FAT12 文件系统，外加一个支持文件管理、鼠标全屏编辑器与 BAT 批处理脚本的 Shell。": "MiniOS is a bare-metal experimental OS for BIOS/MBR and classic PC VMs: a hand-written MBR, protected-mode switch, 256-entry IDT, VGA text output, polled PS/2 keyboard/mouse, ATA PIO disk driver and FAT12 filesystem, plus a shell with file management, a mouse-driven full-screen editor and BAT batch scripts.", "↓ 下载 MiniOS v2.2": "↓ Download MiniOS v2.2", "查看源码仓库": "View source repository", "▸ 运行环境": "▸ Runtime", "QEMU / Hyper-V 第一代": "QEMU / Hyper-V Gen1", "▸ 内存": "▸ RAM", "▸ 镜像": "▸ Image", "▸ 依赖": "▸ Deps", "零外部库": "zero external libs", "目前已经实现的部分": "What is implemented so far", "从第一条引导指令到 Shell 里的一条命令，全部运行在裸机上，不依赖任何主机操作系统或 C 标准库。": "From the first boot instruction to a shell command, everything runs on bare metal with no host OS and no C standard library.", "BIOS / MBR 引导": "BIOS / MBR Boot", "MBR 位于 LBA 0，内含两个主分区表项模拟 C/D 盘，通过 INT 13h 扩展读取把内核加载到 0x10000。": "The MBR at LBA 0 holds two primary partition entries emulating C: and D:, and loads the kernel to 0x10000 via INT 13h extended reads.", "保护模式与 IDT": "Protected Mode & IDT", "启用 A20、加载 GDT、切换 32 位保护模式；建立完整 256 项 IDT，异常统一进入 C 处理函数并安全重启。": "Enables A20, loads the GDT and switches to 32-bit protected mode; a full 256-entry IDT routes exceptions to C handlers and safely reboots.", "VGA 文本 + PS/2 键盘/鼠标": "VGA Text + PS/2 Keyboard/Mouse", "80×25 彩色文本缓冲区输出，PS/2 键盘与鼠标均为轮询读取，支持方向键、退格、回车、组合快捷键，以及编辑器内鼠标移动与点击定位。": "80×25 color text buffer; PS/2 keyboard and mouse are both polled. Supports arrow keys, Backspace, Enter, shortcuts, and in-editor mouse move/click positioning.", "ATA PIO + FAT12": "ATA PIO + FAT12", "直接通过 ATA PIO 读写 IDE 硬盘，自研 FAT12 驱动：目录遍历、文件读写、建目录、删文件与空目录、FAT 链管理。": "Reads/writes the IDE disk directly via ATA PIO with a custom FAT12 driver: directory traversal, file read/write, mkdir, delete files and empty dirs, and FAT-chain management.", "CMD 风格 Shell": "CMD-style Shell", "盘符切换、cd/dir、read/type、write、del、mkdir、rd/rmdir、echo 重定向、copy con，命令大小写不敏感。": "Drive switching, cd/dir, read/type, write, del, mkdir, rd/rmdir, echo redirection and copy con; commands are case-insensitive.", "DOS 风格全屏编辑器": "DOS-style Full-screen Editor", "v1.4 鼠标": "v1.4 Mouse", "edit 命令打开全屏文本编辑器，方向键移动、Backspace 删除、Ctrl+S 保存、Ctrl+Q 退出；v1.4 起支持鼠标移动指针、左键点击定位光标后直接输入，纯静态缓冲区。": "The edit command opens a full-screen text editor: arrows to move, Backspace to delete, Ctrl+S save, Ctrl+Q quit. Since v1.4 it supports a mouse pointer and left-click cursor placement for direct typing, with a pure static buffer.", "BAT 批处理脚本": "BAT Batch Scripts", "v2.2 起是 Windows CMD 常用语法子集解释器：goto/标签、if exist/字符串/errorlevel、for 列表/通配//l//d//f//r、set 与 set /a、%VAR% 与 !VAR!、%~dp0、shift、call、exit /b、&/&&/|| 连接符、| 管道 + find/sort、括号多行块；也可直接输入 demo.bat。": "Since v2.2 the .bat interpreter is a Windows-CMD common-subset engine: goto/labels, if exist/string/errorlevel, for list/wildcard//l//d//f//r, set and set /a, %VAR% and !VAR!, %~dp0, shift, call, exit /b, &/&&/|| chains, | pipes with find/sort and multi-line ( ) blocks; typing demo.bat directly still works.", "零依赖 freestanding": "Zero-dependency Freestanding", "NASM 汇编 + freestanding C，自带字符串、内存、端口 IO 等基础函数，不链接主机 libc，镜像仅 16 MiB。": "NASM assembly plus freestanding C with its own string, memory and port-I/O routines; no host libc is linked, and the image is only 16 MiB.", "中英文双语": "Bilingual Chinese / English", "输入": "Type ", "切中文、": " for Chinese, ", "切英文（别名": " for English (aliases ", "），选择写入 C 盘": "); the choice is saved to C: ", "，下次开机自动沿用；内置 16×16 点阵中文字库，不改动任何已有文件。": ", restored on every boot. A built-in 16×16 bitmap Chinese font is used; no existing file is modified.", "真实 QEMU 运行截图": "Real QEMU Screenshots", "以下均为 v1.4 镜像在 QEMU 11.1（Windows）与 QEMU 6.2（Linux）中自动化实测的原始画面，点击可放大查看。": "Raw automated captures of the v1.4 image on QEMU 11.1 (Windows) and QEMU 6.2 (Linux). Click any image to enlarge.", "edit — 鼠标移动与坐标": "edit — mouse move & coordinates", "edit — 点击定位后输入": "edit — click to place & type", "boot — 启动与 Shell": "boot — startup & shell", "run demo.bat — 非空目录拒绝删除": "run demo.bat — non-empty dir refused", "demo.bat 完整流程 + ver v1.3": "demo.bat full flow + ver v1.3", "rd 边界用例": "rd edge cases", "直接输入 demo.bat": "type demo.bat directly", "鼠标移动 + 反色指针": "Mouse move + inverse pointer", "编辑器内移动鼠标，指针为反色字符块，压在文字上时高亮原字符而不遮挡；右下角实时显示坐标 M:列,行。": "Move the mouse in the editor: the pointer is an inverse character block that highlights the character under it without hiding it; coordinates M:col,row show live at the bottom-right.", "点击定位即输入": "Click to place & type", "左键点击某行某列，光标直接跳到该处，随后键入的字符插入到点击位置，无需再用方向键移动。": "Left-click a row/column and the cursor jumps there; typed characters are inserted at the click point without arrow-key movement.", "引导完成": "Boot complete", "内核启动后进入 32 位裸机 Shell，等待输入命令。": "After boot the kernel enters the 32-bit bare-metal shell, waiting for commands.", "BAT 脚本 + rd 保护": "BAT script + rd guard", "脚本自动建目录、写文件；目录非空时 rd 明确拒绝并提示 is not empty。": "The script creates a directory and writes files automatically; rd clearly refuses a non-empty directory with 'is not empty'.", "完整闭环": "Full loop", "删掉目录内文件后 rd 成功删除，空目录可正常创建与删除；最终根目录只剩预置文件，ver 显示 v1.3。": "After deleting the files inside, rd removes the directory; empty dirs can be created and removed normally. The root ends with only the preset files and ver shows v1.3.", "rd 边界处理": "rd edge handling", "删文件提示 is a file、不存在提示 cannot remove、rd . 拒绝，空目录则 Directory removed。": "Deleting a file says 'is a file', a missing path says 'cannot remove', rd . is refused, and an empty directory says 'Directory removed'.", "直接运行脚本": "Run script directly", "除了 run demo.bat，直接敲 demo.bat 同样会执行当前目录下的批处理脚本。": "Besides run demo.bat, typing demo.bat directly also executes the batch script in the current directory.", "Shell 命令参考": "Shell Command Reference", "命令与文件名均大小写不敏感（FAT12 8.3 短文件名）。输入 help 可在系统内查看。": "Commands and filenames are case-insensitive (FAT12 8.3 short names). Type help inside the system.", "作用": "Description", "切换到 C 盘或 D 盘": "Switch to C: or D: drive", "列出当前目录的文件与子目录": "List files and subdirectories in the current directory", "进入子目录 / 返回上一级目录": "Enter a subdirectory / return to parent", "在屏幕上显示文本文件内容": "Display a text file on screen", "新建或覆盖写入一个文本文件": "Create or overwrite a text file", "删除文件（不删除目录）": "Delete a file (not directories)", "新建目录": "Create a directory", "删除": "Delete ", "空目录": "empty directories", "；非空、是文件或为当前目录时拒绝并提示": "; refuses non-empty dirs, files, or the current directory", "输出文本 / 输出空行；": "Print text / print a blank line; ", "覆盖写入文件、": " overwrite a file, ", "追加": " append", "逐行输入文本，在新行按 Ctrl+Z 结束并保存": "Type text line by line; press Ctrl+Z on a new line to finish and save", "DOS 风格全屏编辑器：方向键移动、Backspace 删除、Ctrl+S 保存、Ctrl+Q 退出；v1.4 支持鼠标移动与左键点击定位": "DOS-style full-screen editor: arrows move, Backspace deletes, Ctrl+S saves, Ctrl+Q quits; v1.4 adds mouse move and left-click placement", "执行 BAT 脚本；v2.2 起支持 &&/||/管道/括号块/for /f 等 CMD 子集语法": "Run a BAT script; since v2.2 it supports CMD-subset syntax such as &amp;&amp;/||/pipes/( ) blocks/for /f", "直接输入脚本名即可运行当前目录下的 .bat": "Type the script name directly to run a .bat in the current directory", "暂停并等待回车，常用于批处理脚本": "Pause and wait for Enter; often used in batch scripts", "清屏": "Clear the screen", "显示 Shell 版本（当前 v2.2）": "Show shell version (currently v2.2)", "触发 int 0x80 异常，验证 IDT 与自动重启流程": "Trigger int 0x80 to verify the IDT and auto-reboot flow", "通过 ACPI S5 关机：扫描 RSDP/FADT/DSDT 解析 _S5 并写 PM1a_CNT（v2.1.2 起；QEMU 与 Hyper-V 第一代均可断电）": "Power off via ACPI S5: scan RSDP/FADT/DSDT for _S5 and write PM1a_CNT (since v2.1.2; powers off on QEMU and Hyper-V Gen1)", "显示帮助信息": "Show help", "关于 BAT：": "About BAT: ", "MiniOS 是裸机系统，没有 Windows 的 cmd.exe / Win32，因此这里的": "MiniOS is a bare-metal OS with no Windows cmd.exe / Win32, so the ", "是": " is ", "MiniOS 内置的文本批处理": "built-in MiniOS text batch", "——逐行执行 MiniOS 自己的命令，不能运行依赖 Windows API 的脚本。": " — it runs MiniOS's own commands line by line and cannot run scripts that depend on the Windows API.", "三分钟跑起来": "Up and running in 3 minutes", "下载压缩包后，QEMU 用户直接用 raw 镜像；Hyper-V 用户用固定大小 VHDX。": "After downloading the archive, QEMU users use the raw image directly; Hyper-V users use the fixed-size VHDX.", "QEMU 启动（推荐）": "QEMU boot (recommended)", "安装 QEMU for Windows 后，在解压目录执行：": "After installing QEMU for Windows, run this in the extracted folder:", "复制": "Copy", "Linux / WSL 下也可以": "On Linux / WSL you can also ", "；Windows 可直接双击": "; on Windows just double-click ", "。进入后输入": "Once inside, type ", "即可观看完整演示。": " to watch the full demo.", "从源码构建": "Build from source", "Linux / WSL（需 nasm、gcc-multilib、binutils、python3、qemu-utils）：": "Linux / WSL (needs nasm, gcc-multilib, binutils, python3, qemu-utils):", "Windows 安装 NASM、支持": "On Windows install NASM, a GCC supporting ", "的 GCC、Python 3 与 QEMU 后运行": " and Python 3 and QEMU, then run ", "，产物为": "; outputs are ", "与": " and ", "Hyper-V 第一代虚拟机": "Hyper-V Generation 1 VM", "打开 Hyper-V 管理器，选择「新建 → 虚拟机」，名称随意。": "Open Hyper-V Manager, choose New → Virtual Machine; any name works.", "代数选择": "For generation choose ", "第一代（Generation 1）": "Generation 1", "——本项目使用 BIOS/MBR，不能用第二代 UEFI。": " — this project uses BIOS/MBR, not Gen2 UEFI.", "内存建议": "Recommended RAM: ", "64 MB 或更高": "64 MB or more", "，网络可选择「未连接」。": "; the network may be left Not connected.", "连接虚拟硬盘时选择「使用现有虚拟硬盘」，浏览并选择": "When connecting the virtual disk, choose Use an existing virtual hard disk and browse to ", "在虚拟机设置中确认 IDE 控制器挂载该 VHDX，并设为": "In VM settings confirm the IDE controller mounts this VHDX and set it as ", "第一启动设备": "the first boot device", "，然后启动。": ", then start.", "磁盘布局：": "Disk layout: ", "16 MiB raw 镜像中，C: 为 6 MiB FAT12 主分区（LBA 2048），D: 为 6 MiB（LBA 14336），其余为未使用空间。VHDX 内部仍是 MBR + FAT12，无需再转换为 VHD。": "In the 16 MiB raw image, C: is a 6 MiB FAT12 primary partition (LBA 2048), D: is 6 MiB (LBA 14336), and the rest is unused. The VHDX is still MBR + FAT12 internally; no VHD conversion is needed.", "下载与自动更新": "Download & Auto-update", "更新包托管在 GitHub Releases；版本清单随官网同源分发（并提供 jsDelivr / raw 备用源与 6 秒超时），国内网络也能较快检查更新。": "Packages are hosted on GitHub Releases; the manifest is served same-origin with jsDelivr/raw fallbacks and a 6s timeout, so update checks stay fast even on slow networks.", "发布于 2026-12-13 · 最新稳定版": "Released 2026-12-13 · latest stable", "文件大小": "Size ", "包含": "Includes ", "源码 + raw + vhdx + 测试脚本": "source + raw + vhdx + test scripts", "协议": "Channel ", "Release 页面 / 更新说明": "Release page / Notes", "🔄 客户端自动检查更新": "🔄 Client auto-update check", "仓库附带纯 PowerShell 脚本": "The repo ships a pure PowerShell script ", "，无需 Python、无需登录 GitHub：": "; no Python and no GitHub login needed:", "清单依次尝试": "The manifest tries in order ", "，多源回退。": " with multi-source fallback.", "下载后校验 SHA256，不一致不会更新本地版本记录。": "SHA256 is verified after download; a mismatch never updates the local version record.", "检查并下载；": " checks and downloads; ", "用于开机静默检查，有新版弹窗询问。": " is for silent boot checks; a popup asks when a new version exists.", "📦 包内容说明": "📦 Package contents", "：全部 NASM 汇编与 freestanding C 源码、链接脚本。": ": all NASM assembly and freestanding C sources plus linker scripts.", "：FAT12 镜像生成、镜像组装与 QEMU 自动化冒烟测试脚本。": ": FAT12 image generation, image assembly and automated QEMU smoke-test scripts.", "：16 MiB 原始硬盘镜像，QEMU 直接使用。": ": 16 MiB raw disk image, used directly by QEMU.", "：固定大小 VHDX，供 Hyper-V 第一代导入。": ": fixed-size VHDX for Hyper-V Generation 1 import.", "：完整构建、运行与磁盘布局文档。": ": full build, run and disk-layout documentation.", "历史版本：": "Older releases:", "一个用 NASM 汇编与 freestanding C 从零写起的 32 位裸机 FAT12 操作系统。仅供学习与交流，不附带任何担保。": "A 32-bit bare-metal FAT12 OS written from scratch in NASM assembly and freestanding C. For learning and exchange only, with no warranty.", "GitHub 仓库": "GitHub Repo", "全部 Releases": "All Releases", "v2.4 发布页": "v2.4 Release", "项目状态 / 已知限制": "Status & Limits", "▸ 版本": "▸ Version", "稳定 v2.4 · 开发中 v3.0-dev": "Stable v2.4 · dev v3.0-dev", "历史版本（均为 GitHub Releases 中真实存在的 tag）：": "Older releases (all real tags on GitHub Releases):", "命令参考": "Command Reference", "MiniOS 首页": "MiniOS home", "MiniOS 终端演示": "MiniOS terminal demo", "回到顶部": "Back to top", "截图放大查看": "Enlarge screenshot", "关闭": "Close", "编辑器内鼠标指针移动到 M:10,02，压在字符 K 上反色高亮": "Editor mouse pointer moved to M:10,02, inverse-highlighting the character K", "左键点击第 10 列后输入 X，字符插入到点击位置": "After left-clicking column 10 and typing X, the character is inserted at the click point", "MiniOS 启动画面，显示 kernel started 与 C:/> 提示符": "MiniOS boot screen showing kernel started and the C:/> prompt", "运行 demo.bat，rd TESTDIR 提示目录非空": "Running demo.bat; rd TESTDIR reports the directory is not empty", "demo.bat 完整执行：删文件、删目录、建删空目录、最终 dir 与 ver v1.3": "Full demo.bat run: delete files, remove dirs, create/remove empty dirs, final dir and ver v1.3", "rd 删除文件、不存在目录、当前目录的提示，以及空目录成功删除": "rd messages for file, missing dir and current dir, plus successful empty-dir removal", "不使用 run 命令，直接输入 demo.bat 也能运行脚本": "Typing demo.bat directly runs the script without the run command", "开机检查更新支持多镜像回退": "Boot update check supports multi-mirror fallback", "：raw 被掐（": ": when raw is cut off (", "）时自动换 jsDelivr → ghfast.top → gh-proxy.com → gitmirror，哪个答上来就用哪个，": ") it automatically switches to jsDelivr → ghfast.top → gh-proxy.com → gitmirror, using whichever answers,", "也走同一个源。": " also uses the same source.", "每次失败自动重试 3 次，全过程打印；全挂时给出": "Each failure auto-retries 3 times with full logging; if all fail it prints", "实机 Hyper-V 现场：raw 三次握手被打断，切到 jsDelivr 后握手成功并正确判定版本。": "On real Hyper-V the raw three-way handshake was interrupted; after switching to jsDelivr the handshake succeeded and the version was judged correctly.", "修复 Hyper-V 上 DHCP 拿不到地址": "Fix DHCP failing to get an address on Hyper-V", "：21140 的 CSR6 补上 SF（存储转发，bit21）、FD（全双工，bit9）、HBD（关心跳检测，bit0）。QEMU 的 tulip 模型不实现发送阈值，所以模拟器里一直看不出来。": ": CSR6 of the 21140 now sets SF (store-and-forward, bit21), FD (full-duplex, bit9) and HBD (heartbeat detect, bit0). QEMU's tulip model does not implement the transmit threshold, so it was invisible in the emulator.", "实机实测（Hyper-V 第一代 + 旧版网络适配器）：": "Real-machine test (Hyper-V Gen1 + legacy network adapter):", "→ DNS → TLS 握手 →": "→ DNS → TLS handshake →", "开机那行直接打印 MAC；DHCP 失败时打印": "The boot line prints the MAC directly; on DHCP failure it prints", "，卡在哪一眼看得出。": ", so you can see at a glance where it is stuck.", "更新请求失败自动重试最多 3 次（": "Failed update requests auto-retry up to 3 times (", "）。": ").", "新增": "Added ", "DEC 21140（tulip）驱动": "DEC 21140 (tulip) driver", "：Hyper-V 第一代的“旧版网络适配器”终于能联网。合成网卡走 VMBus，裸机内核看不见，这张才是模拟真硬件的那张。": ": the legacy network adapter of Hyper-V Gen1 can finally connect. The synthetic NIC uses VMBus and is invisible to the bare-metal kernel; this one emulates real hardware.", "CSR 按": "CSRs are accessed via", "访问，I/O BAR 与内存 BAR 都支持；6 个接收描述符、2 个发送描述符，纯轮询。": "; both I/O BAR and memory BAR are supported; 6 RX descriptors and 2 TX descriptors, pure polling.", "MAC 通过 93C46 串行 EEPROM 读取，失败时退回固定 MAC 并告警；启动发 192 字节 setup frame 设过滤器 + 开混杂模式。": "The MAC is read from a 93C46 serial EEPROM; on failure it falls back to a fixed MAC and warns. At boot it sends a 192-byte setup frame to set the filter and enable promiscuous mode.", "找不到受支持网卡时不再静默跳过开机检查，明确打印“已跳过”与": "When no supported NIC is found, the boot check is no longer silently skipped; it clearly prints 'skipped' and a", "提示。": " hint.", "（改文件名 / 只改后缀）与内置": " (rename file / change extension only) and the built-in", "C 解释器（词法 + 递归下降 + 树遍历，支持函数与递归）。": " C interpreter (lexer + recursive descent + tree walk, supports functions and recursion).", "新增 PS/2 鼠标驱动（轮询，与键盘共用 8042 控制器，不使用中断），启动提示": "Added a PS/2 mouse driver (polled, shares the 8042 controller with the keyboard, no interrupts); at boot it prints", "全屏编辑器支持鼠标：移动指针、左键点击定位光标，点击后可直接输入；指针反色高亮原字符，不遮挡内容。": "The full-screen editor supports the mouse: move the pointer, left-click to place the cursor, then type directly; the pointer inverse-highlights the character without hiding content.", "编辑器状态栏右下角实时显示鼠标坐标": "The editor status bar shows live mouse coordinates at the bottom-right", "；退出编辑器后指针自动消失。": "; the pointer disappears automatically after exiting the editor.", "修复编辑器标题栏 Ctrl+S Save 与 Ctrl+Q Quit 提示文字粘连的问题；Shell 版本号升级到 v1.4。": "Fixed the editor title-bar overlap between the Ctrl+S Save and Ctrl+Q Quit hints; shell version bumped to v1.4.", "删除空目录；非空、文件或当前目录会被拒绝并给出明确提示。": " delete empty directories; non-empty dirs, files and the current directory are refused with a clear message.", "新增 BAT 批处理执行器：": "Added a BAT batch executor: ", "与直接输入脚本名均可运行，支持 REM/:: 注释、@echo off、echo.、pause 与一层嵌套。": " and typing the script name directly both run it; supports REM/:: comments, @echo off, echo., pause and one level of nesting.", "修复": "Fixed ", "无法返回上一级目录的问题（. / .. 名称规范化错误）。": " failing to return to the parent directory (a . / .. name normalization bug).", "空行被命令前缀匹配误判为未知命令的问题。": " blank lines being misclassified as unknown commands by prefix matching.", "C 盘根目录预置": "The C: root ships with the ", "演示脚本，Shell 版本号升级到 v1.3。": " demo script; shell version bumped to v1.3.", "删除文件。": " delete files.", "新建文件夹。": " create directories.", "FAT12 驱动支持创建目录与删除文件（释放 FAT 链并标记目录项 0xE5）。": "The FAT12 driver supports creating directories and deleting files (freeing FAT chains and marking directory entries 0xE5).", "Shell 版本号升级到 v1.2。": "Shell version bumped to v1.2."};
  var TEXT_STORE = new WeakMap();
  var ATTR_STORE = new Map();
  var lang = "zh";
  function trim(s){ return s.replace(/^[\s\uFEFF]+|[\s\uFEFF]+$/g,""); }
  function translate(core){
    if(Object.prototype.hasOwnProperty.call(EXACT, core)) return EXACT[core];
    return null;
  }
  function walkText(toEn){
    var w = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT, {
      acceptNode:function(n){
        var p=n.parentNode;
        if(!p || p.nodeType!==1) return NodeFilter.FILTER_REJECT;
        var tag=p.nodeName;
        if(tag==="SCRIPT"||tag==="STYLE"||tag==="NOSCRIPT") return NodeFilter.FILTER_REJECT;
        if(p.closest && (p.closest("#termBody")||p.closest("[data-dyn]")||p.closest("[data-i18n-skip]"))) return NodeFilter.FILTER_REJECT;
        if(!n.nodeValue || !n.nodeValue.trim()) return NodeFilter.FILTER_REJECT;
        return NodeFilter.FILTER_ACCEPT;
      }
    });
    var nodes=[], x;
    while((x=w.nextNode())) nodes.push(x);
    nodes.forEach(function(node){
      var raw=node.nodeValue, core=trim(raw);
      if(toEn){
        var en=translate(core);
        if(en!=null){
          if(!TEXT_STORE.has(node)) TEXT_STORE.set(node, raw);
          var lm=raw.match(/^\s*/)[0], tm=raw.match(/\s*$/)[0];
          node.nodeValue=lm+en+tm;
        }
      }else if(TEXT_STORE.has(node)){
        node.nodeValue=TEXT_STORE.get(node); TEXT_STORE.delete(node);
      }
    });
  }
  function walkAttrs(toEn){
    var els=document.querySelectorAll("[alt],[aria-label],[title]");
    els.forEach(function(el){
      if(el.closest && (el.closest("#termBody")||el.closest("[data-i18n-skip]"))) return;
      ["alt","aria-label","title"].forEach(function(a){
        if(!el.hasAttribute(a)) return;
        var key=el+"@"+a, v=el.getAttribute(a), core=trim(v);
        if(toEn){
          var en=translate(core);
          if(en!=null){ if(!ATTR_STORE.has(key)) ATTR_STORE.set(key, v); el.setAttribute(a,en); }
        }else if(ATTR_STORE.has(key)){
          el.setAttribute(a, ATTR_STORE.get(key)); ATTR_STORE.delete(key);
        }
      });
    });
  }
  function apply(l){
    lang=l;
    document.documentElement.lang=(l==="en"?"en":"zh-CN");
    document.title=(l==="en")?"MiniOS · 32-bit Bare-metal FAT12 OS":"MiniOS · 32 位裸机 FAT12 操作系统";
    var btn=document.getElementById("langToggle");
    if(btn) btn.textContent=(l==="en"?"中文":"EN");
    walkText(l==="en");
    walkAttrs(l==="en");
    try{ localStorage.setItem("minios-lang", l); }catch(e){}
    document.dispatchEvent(new CustomEvent("mini:langchange",{detail:{lang:l}}));
  }
  window.__miniLang={apply:function(){apply(lang);}, get lang(){return lang;}};
  function initial(){
    var saved=null;
    try{ saved=localStorage.getItem("minios-lang"); }catch(e){}
    if(saved==="en"||saved==="zh") return saved;
    var nav=(navigator.language||"").toLowerCase();
    return nav.indexOf("zh")===0 ? "zh" : "en";
  }
  function boot(){
    var btn=document.getElementById("langToggle");
    if(btn) btn.addEventListener("click", function(){ apply(lang==="en"?"zh":"en"); });
    apply(initial());
  }
  if(document.readyState==="loading") document.addEventListener("DOMContentLoaded", boot);
  else boot();
})();
