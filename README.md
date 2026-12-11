# MiniOS Update

MiniOS 的在线更新分发仓库。更新包通过 **GitHub Releases** 发布，版本清单 `manifest.json` 放在仓库根目录，Windows 客户端 `check-update.ps1` 自动检查新版本、下载并校验 SHA256。

> 本仓库替代原来的自建局域网 / 公网更新服务器：不需要自己的公网 IP、不需要一直开机挂服务，也不会让家庭宽带直接暴露在公网。

---

## 这是什么

- `manifest.json`：版本清单（最新版本号、更新说明、文件大小、SHA256、下载地址）。
- `check-update.ps1`：纯 PowerShell 客户端，**不需要 Python、不需要登录 GitHub**，任何 Windows 电脑都能跑。
- `updates/`（Release 资产）：实际的 `mini-os-vX.Y.zip` 更新包，通过 GitHub Release 下载。

---

## 快速使用（检查 / 下载更新）

1. 下载仓库根目录的 `check-update.ps1`（在本页右上角 **Code → Download ZIP**，或单独打开该文件后“原始内容”另存）。
2. 把它放到一个固定文件夹（例如 `D:\MiniOS\update\`），在该文件夹打开 PowerShell：

```powershell
# 只检查有没有新版本（不下载）
powershell -ExecutionPolicy Bypass -File .\check-update.ps1

# 检查并自动下载、校验 SHA256、更新本地版本记录
powershell -ExecutionPolicy Bypass -File .\check-update.ps1 -Download

# 开机静默模式（有新版弹窗询问，无新版不打扰）
powershell -ExecutionPolicy Bypass -File .\check-update.ps1 -Auto
```

- 本地版本记录在 `local-version.txt`（没有该文件则视为 `0.0`）；
- 下载的包放在 `downloads\`；
- 检查过程写在 `logs\check.log`。

> 想开机自动检查：把 `check-update.ps1 -Auto` 挂到“任务计划程序”的登录触发器即可（原来的 `MiniOS-CheckUpdate` 任务已随本地服务器一起卸载，需要时可重新创建）。

---

## 国内网络说明（重要）

GitHub 在国内访问可能不稳定，客户端已内置多源回退：

- **清单 `manifest.json`**：依次尝试
  1. `cdn.jsdelivr.net/gh/...`（jsDelivr CDN 镜像，国内访问快，实测约 1 秒）
  2. `raw.githubusercontent.com`（GitHub 官方，内容最新，但国内直连可能超时）
  3. `ghproxy.net` 代理
- **更新包下载**：先试 GitHub Release 官方链接（实测约 1.6 秒），失败自动尝试 `gh-proxy.com`、`ghproxy.net` 镜像。

如果所有源都不通：

- 开启代理 / VPN 后重试；或
- 直接在本仓库的 **Releases** 页面手动下载对应版本的 zip。

---

## 发布新版本（维护者）

### 方式一：GitHub CLI（推荐，已在开发机安装）

```powershell
# 1. 构建好新的 mini-os.zip（例如 v1.4），复制为 updates\mini-os-v1.4.zip
# 2. 发布 Release 并上传更新包
gh release create v1.4 updates\mini-os-v1.4.zip `
  --title "MiniOS v1.4" `
  --notes "更新说明第一条`n更新说明第二条"

# 3. 更新 manifest.json（version / file / size / sha256 / notes），提交推送
git add manifest.json
git commit -m "release v1.4"
git push
```

计算 SHA256：

```powershell
(Get-FileHash .\updates\mini-os-v1.4.zip -Algorithm SHA256).Hash.ToLower()
```

### 方式二：让豆包用 GitHub 插件发布

直接告诉豆包新版本号、zip 路径和更新说明，由它通过 GitHub 插件更新 `manifest.json` 并发布 Release。

### 方式三：网页手动发布

1. 仓库页 **Releases → Draft a new release**；
2. Tag 填 `v1.4`，标题填 `MiniOS v1.4`，上传 `mini-os-v1.4.zip`，发布；
3. 编辑根目录 `manifest.json`，把 `latest_version` 和 `releases` 改成新版本（`file` 填 Release 资产链接），提交。

---

## 目录结构

仓库 `main` 分支根目录只放 3 个文本文件：

```
MiniOS-Update/
├─ README.md             本说明
├─ manifest.json         版本清单（客户端读取）
└─ check-update.ps1      Windows 检查/下载客户端
```

实际更新包 `mini-os-vX.Y.zip` **不放进仓库**，而是作为 GitHub Release 资产上传（见 [Releases 页](https://github.com/ceshidarui/MiniOS-Update/releases)）；本地开发目录里的 `updates/` 仅用于暂存待发布的 zip。

---

## 安全说明

- 每个更新包都记录 **SHA256**，客户端下载后比对哈希，不一致就不更新本地版本记录；
- 仓库为公开仓库，更新包可被任何人下载，但包内只有 MiniOS 镜像，不含账号密码等敏感信息；
- 客户端只读取清单和下载更新包，不执行包内任何程序（解压 / 写盘由你自己决定）。

---

## 限制：MiniOS 裸机本身还不能联网

目前 MiniOS 是 32 位裸机系统，还没有网卡驱动和 TCP/IP 协议栈，无法自己访问 GitHub。现在的“检查更新”客户端运行在 **Windows** 上。将来实现网卡驱动 → TCP/IP → HTTP 客户端后，可直接读取本仓库的 `manifest.json`。
