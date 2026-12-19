# MiniOS Chat v1.0 发布版 — Windows / Android 跨端聊天

把 MiniOS 内置的局域网文字聊天软件移植成两个独立产物：

| 产物 | 形态 | 大小 | 依赖 |
|---|---|---|---|
| `MiniOS-Chat-Windows-v1.0.exe` | PE32+ x86-64 GUI 程序 | 51 KB | 仅 Windows 自带 DLL（KERNEL32 / msvcrt / USER32 / WS2_32 / IPHLPAPI），无需安装运行时 |
| `MiniOS-Chat-Android-v1.0.apk` | Android 安装包（debug 自签名，versionCode 1 / 1.0） | 20.9 KB | minSdk 21（Android 5.0），targetSdk 33；仅申请 INTERNET 权限 |

两端与 MiniOS 内置聊天使用**同一套 UDP 协议**，可以互相配对通信（MiniOS ↔ exe、MiniOS ↔ apk、exe ↔ exe、exe ↔ apk…）。
v1.0 是首个正式发布版（此前的 v1 / v2 / v3 都是未对外发布的开发迭代，v1.0 = 开发版 v3 的最终形态）。APK 使用仓库内的调试证书签名。

## 使用方法

1. 两端网络互通（同一局域网，或一端是公网地址），防火墙放行 **UDP 51515**（Windows 首次运行会弹防火墙授权，请勾选“专用/公用网络”并允许）。
2. Windows 端双击 exe；Android 端安装 APK（需允许“未知来源/侧载安装”）。
3. 窗口/界面顶部会列出**你自己**的 IPv4 / IPv6——把它发给对方。
4. 在地址框输入**对方**的地址（只填地址，不带端口），点“连接”或直接回车。双方都填好后自动配对。
5. 配对完成后在输入框发文字，回车或点“发送”。对方收到后本端会显示“**已送达（对方已收到）**”。

## 协议（与 MiniOS `chat.c` 一致）

- 传输：UDP，端口 51515；源端口也必须是 51515。
- 报文（大端序）：

  | 偏移 | 长度 | 内容 |
  |---|---|---|
  | 0 | 4 | 魔数 `MCHT` |
  | 4 | 1 | 类型：1 HELLO / 2 MSG / 3 ACK |
  | 5 | 1 | 保留 0 |
  | 6 | 2 | 序列号 seq（BE16） |
  | 8 | 2 | 数据长度 len（BE16） |
  | 10 | 2 | 保留 0 |
  | 12 | len | 消息体，UTF-8，≤120 字节 |

- HELLO：等待期每 500 ms 一次，配对后每 2000 ms 一次；收到来自对端的合法包即完成配对。
- MSG：带序列号去重（窗口 8），对端回 ACK；未确认的消息每 500 ms 重传，最多 6 次；收到 ACK 后提示“已送达”。
- 纯文字，**不支持文件传输**。

## v1.0 修掉的问题（相对早期开发版）

Android（`MainActivity.java` + `ChatCore.java` + `HandlerThread`）：
1. **主线程做网络**：早期版本的 `tick` 跑在主线程 Handler 上（里面 `socket.send()`），`doConnect` 的 DNS 解析也在主线程——Android 会直接抛 `NetworkOnMainThreadException`，发送必失败或界面卡住。v1.0 把 绑定 / 收发 / 定时器 / DNS 全部放到专用 `HandlerThread("minios-chat-net")`，UI 线程只操作控件。
2. 协议状态机抽成纯 Java 的 `ChatCore.java`（无任何 android 依赖），可以在普通 JVM 上跑测试（见下）。
3. 状态/待确认队列在早期版本里被接收线程和 UI 线程同时修改；v1.0 所有 `ChatCore` 方法都在同一网络线程上串行执行并加锁。
4. 新增“已送达（对方已收到）”提示（对端回 ACK 才显示），发送失败会显示原因。
5. IPv4/IPv6：仍优先绑一个双栈 `::` 套接字，失败再退回 `0.0.0.0`。

Windows（`chat_win.c`）：
1. `bind` 前加 `SO_REUSEADDR`，避免端口处于 TIME_WAIT/被同机其他程序占用时直接失败；绑定失败仍会在日志与状态栏明确提示。
2. 地址输入容错：自动去掉首尾空白；接受 `[IPv6]` 括号写法、`fe80::…%网卡号` 作用域写法。
3. 拒绝 `0.0.0.0` 和广播地址这类无意义的目标。
4. 收到对端 ACK 时在日志里显示“已送达（对方已收到，seq=N）”。
5. 启动日志增加 Windows 防火墙放行提示。

## 已验证 / 未验证（实事求是）

**已验证（v1.0 发布版实测）**：
- **Windows exe（wine 6.0.3 实际运行，xdotool 真实点击/键入）↔ 参考对端（与 chat.c 同规则）**：配对、ASCII/中文发送与回显、收到对端消息、“已送达（seq=1）”、130 字节超长消息按 120 字节截断——全部通过。
- **Windows exe（wine）↔ 真实 MiniOS（QEMU + tulip 网卡 + SLIRP，本机 UDP 中继）**：双方向配对成功；exe 发 `hello from win exe`，MiniOS 聊天界面显示 `Peer: hello from win exe` 且 exe 端显示“已送达（seq=1）”；MiniOS 发 `hi exe from minios`，exe 端显示该消息、MiniOS 端显示 `Delivered.`。
  - 注：wine 环境没有中文字体，exe 界面里中文显示为方框，仅影响 wine 下的显示，不影响收发；真实 Windows 自带中文字体。

**已验证（Android 核心逻辑，JVM）**：
- `ChatCore` 在 JDK 17 上用真实 UDP 套接字与参考对端（`refpeer.py --echo`）联调：未配对时拒绝发送、HELLO 配对、`hello java 你好` 往返且收到“已送达”、120 字节超长截断标志、中文按字符边界截断（40 个汉字 = 120 字节）、伪造/非法报文被忽略——全部 PASS（源码 `android/test/ChatCoreJvmTest.java`）。
- APK 产物：`aapt2 dump badging`（versionCode 1 / versionName 1.0，launchable activity 正确）、`zipalign -c 4` 通过、`apksigner verify` 签名有效、`dexdump` 含 `ChatCore` 与 `MainActivity` 类。

**未验证**：
- 本环境没有 Android 真机/模拟器，**APK 的界面与 Android 运行时行为未在真实 Android 上跑过**；核心协议逻辑已在 JVM 测过。
- 真实 Windows（非 wine）上的运行与防火墙弹窗未实测，wine 下功能正常。

## 已知限制

- IPv4 直连最稳；IPv6 链路本地地址（`fe80::`）需要带 `%网卡`，跨网段 IPv6 要两端全局地址可达。
- 消息上限 120 字节 UTF-8（与 MiniOS 原版一致），超长会被截断并提示。
- 没有离线消息、历史记录、头像或昵称。
- APK 为自签名 debug 证书，非商店发布证书。
- 构建注意：`d8`（build-tools 33 / R8 3.3）读 JDK 25 编出的 class 会内部报错，构建脚本已固定用 JDK 17 编译（`android/build.sh` 里 `JAVAC` 指向 `tools/jdk-17.0.21.1+2`）。

## 目录

```
chat-portable/
├── common/chat_proto.h        协议编解码（Windows 端与测试共用）
├── common/test_proto.c        帧格式单元测试
├── common/test_peer.py        chat.c 等价行为的参考端
├── common/test_udp_client.c   回环端到端联调客户端
├── windows/chat_win.c         Windows 客户端（v1.0）
├── windows/build.sh           编译 exe（x86_64-w64-mingw32-gcc）
└── android/
    ├── src/com/minios/chat/ChatCore.java     协议核心（纯 Java，可 JVM 测试）
    ├── src/com/minios/chat/MainActivity.java 界面 + 网络线程（v1.0）
    ├── test/ChatCoreJvmTest.java             JVM 联调测试
    └── build.sh                              aapt2 + javac + d8 + zipalign + apksigner
```