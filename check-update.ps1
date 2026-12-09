# check-update.ps1 —— MiniOS GitHub 更新检查客户端（纯 PowerShell，无需 Python，无需登录 GitHub）
#
# 数据来源（公开仓库 ceshidarui/MiniOS-Update）：
#   清单 manifest.json：优先 jsDelivr CDN 镜像（国内访问快），失败自动切 GitHub 官方 raw / ghproxy
#   更新包：GitHub Release 固定链接，失败自动尝试 gh-proxy.com / ghproxy.net 镜像
#
# 用法：
#   只检查：      powershell -ExecutionPolicy Bypass -File .\check-update.ps1
#   检查并下载：  powershell -ExecutionPolicy Bypass -File .\check-update.ps1 -Download
#   开机静默：    powershell -ExecutionPolicy Bypass -File .\check-update.ps1 -Auto
#   自定义清单：  -ManifestUrl https://你的地址/manifest.json
#
# 说明：
#   - 本地版本记录在 local-version.txt（没有该文件则视为 0.0）
#   - 下载后校验 SHA256，不一致则不更新版本记录
#   - -Auto 模式用于开机自启：有新版弹窗询问，无新版不打扰，全过程写 logs\check.log
[CmdletBinding()]
param(
    [string]$ManifestUrl = '',
    [string]$LocalVersionFile = '',
    [switch]$Download,
    [switch]$Auto,
    [int]$TimeoutSec = 20
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
# Windows PowerShell 5.1 默认可能只用 TLS1.0，GitHub 要求 TLS1.2
try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch {}

$dir = $PSScriptRoot
if (-not $dir) { $dir = Split-Path -Parent $MyInvocation.MyCommand.Path }

$Owner  = 'ceshidarui'
$Repo   = 'MiniOS-Update'
$Branch = 'main'

# 清单候选地址（按顺序尝试，第一个成功即用）
if ($ManifestUrl) {
    $manifestUrls = @($ManifestUrl)
} else {
    $manifestUrls = @(
        "https://cdn.jsdelivr.net/gh/$Owner/$Repo@$Branch/manifest.json",
        "https://raw.githubusercontent.com/$Owner/$Repo/$Branch/manifest.json",
        "https://ghproxy.net/https://raw.githubusercontent.com/$Owner/$Repo/$Branch/manifest.json"
    )
}

if (-not $LocalVersionFile) { $LocalVersionFile = Join-Path $dir 'local-version.txt' }

$logDir = Join-Path $dir 'logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$logFile = Join-Path $logDir 'check.log'

function Write-Log {
    param([string]$Message, [string]$Level = 'INFO')
    $line = "{0} {1} {2}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $Level, $Message
    Add-Content -LiteralPath $logFile -Value $line -Encoding UTF8
    if (-not $Auto) { Write-Host $line }
}

function Convert-ToVersion {
    param([string]$Text)
    try { return [version]$Text } catch { return [version]'0.0' }
}

# 读取本地版本（ReadAllText 会自动去掉 UTF-8 BOM）
$local = '0.0'
if (Test-Path $LocalVersionFile) {
    $raw = [System.IO.File]::ReadAllText($LocalVersionFile).Trim()
    if ($raw) { $local = $raw }
}

# 拉取清单：多源回退，每个源重试 2 次
$manifest = $null
$usedUrl = ''
foreach ($u in $manifestUrls) {
    for ($i = 1; $i -le 2; $i++) {
        try {
            $resp = Invoke-WebRequest -Uri $u -UseBasicParsing -TimeoutSec $TimeoutSec -Headers @{ 'Cache-Control' = 'no-cache' }
            $manifest = $resp.Content | ConvertFrom-Json
            $usedUrl = $u
            break
        } catch {
            Write-Log "拉取清单失败[$u] 第 $i/2 次: $($_.Exception.Message)" 'WARN'
            if ($i -lt 2) { Start-Sleep -Seconds 2 }
        }
    }
    if ($manifest) { break }
}

if (-not $manifest) {
    Write-Log "所有清单源均无法连接，本次跳过检查。" 'ERROR'
    if (-not $Auto) { Write-Host "无法连接更新源（GitHub 及镜像均失败），请检查网络或代理。" -ForegroundColor Red }
    exit 2
}
Write-Log "清单来源: $usedUrl"

$latest = [string]$manifest.latest_version
if (-not $latest) {
    Write-Log '清单中没有 latest_version。' 'ERROR'
    if (-not $Auto) { Write-Host '更新清单缺少 latest_version 字段。' -ForegroundColor Yellow }
    exit 0
}

$hasUpdate = (Convert-ToVersion $latest) -gt (Convert-ToVersion $local)
Write-Log "本地版本=$local  最新版本=$latest  有更新=$hasUpdate"

if (-not $hasUpdate) {
    if (-not $Auto) { Write-Host "已是最新版本 v$local（服务器最新 v$latest）。" -ForegroundColor Green }
    exit 0
}

# 找到最新版本对应的发布记录
$rel = $manifest.releases | Where-Object { [string]$_.version -eq $latest } | Select-Object -First 1
if (-not $rel -and $manifest.releases) { $rel = @($manifest.releases)[0] }
$notes = if ($rel -and $rel.notes) { ($rel.notes -join "`n") } else { '' }
$size  = if ($rel) { [int64]$rel.size } else { 0 }
$sha   = if ($rel) { [string]$rel.sha256 } else { '' }
$file  = if ($rel) { [string]$rel.file } else { '' }

# 兼容相对路径：不以 http 开头时，拼到 raw 仓库根
if ($file -and $file -notmatch '^https?://') {
    $file = "https://raw.githubusercontent.com/$Owner/$Repo/$Branch/$($file.TrimStart('/'))"
}
$url = $file

Write-Log "发现新版本 v$latest（当前 v$local），大小 $size 字节，地址 $url"
if (-not $Auto) {
    Write-Host ""
    Write-Host "发现 MiniOS 新版本 v$latest（当前 v$local）" -ForegroundColor Yellow
    if ($notes) { Write-Host "更新说明：`n$notes" }
    Write-Host "下载地址：$url"
    Write-Host ""
}

$doDownload = [bool]$Download
if ($Auto) {
    Add-Type -AssemblyName System.Windows.Forms
    $prompt = "发现 MiniOS 新版本 v$latest（当前 v$local）。`n`n$notes`n`n是否立即下载并更新？"
    $answer = [System.Windows.Forms.MessageBox]::Show($prompt, 'MiniOS 更新可用', 'YesNo', 'Information')
    if ($answer -eq [System.Windows.Forms.DialogResult]::Yes) {
        $doDownload = $true
    } else {
        Write-Log '用户在弹窗中选择暂不下载。'
        exit 0
    }
}

if (-not $doDownload) {
    if (-not $Auto) { Write-Host "如需自动下载，请加 -Download 参数。" -ForegroundColor Cyan }
    exit 0
}

# 生成下载地址候选：官方地址 + 国内镜像前缀（仅对 GitHub 域名生效）
function Get-DownloadCandidates {
    param([string]$Url)
    $list = New-Object System.Collections.Generic.List[string]
    $list.Add($Url)
    if ($Url -match '^https?://(github\.com|raw\.githubusercontent\.com|objects\.githubusercontent\.com|release-assets\.githubusercontent\.com)/') {
        $list.Add("https://gh-proxy.com/$Url")
        $list.Add("https://ghproxy.net/$Url")
    }
    return ,$list
}

$dlDir = Join-Path $dir 'downloads'
New-Item -ItemType Directory -Force -Path $dlDir | Out-Null
$outName = Split-Path $url -Leaf
if (-not $outName) { $outName = "mini-os-v$latest.zip" }
$out = Join-Path $dlDir $outName

$downloaded = $false
foreach ($cand in (Get-DownloadCandidates -Url $url)) {
    try {
        Write-Log "尝试下载: $cand"
        Invoke-WebRequest -Uri $cand -OutFile $out -TimeoutSec 300 -UseBasicParsing
        if ((Test-Path $out) -and (Get-Item $out).Length -gt 0) { $downloaded = $true; break }
    } catch {
        Write-Log "下载失败[$cand]: $($_.Exception.Message)" 'WARN'
    }
}

if (-not $downloaded) {
    Write-Log '所有下载源均失败。' 'ERROR'
    if (-not $Auto) { Write-Host '下载失败：官方源和镜像均不可用，可挂代理后重试，或手动到 Releases 页下载。' -ForegroundColor Red }
    exit 4
}

# SHA256 校验
$actualHash = (Get-FileHash -LiteralPath $out -Algorithm SHA256).Hash.ToLower()
if ($sha -and $actualHash -ne $sha.ToLower()) {
    Write-Log "SHA256 校验失败！期望=$sha 实际=$actualHash" 'ERROR'
    if (-not $Auto) { Write-Host '下载文件 SHA256 校验失败，未更新版本记录。' -ForegroundColor Red }
    exit 3
}

# 校验通过，更新本地版本记录（无 BOM）
[System.IO.File]::WriteAllText($LocalVersionFile, $latest, (New-Object System.Text.UTF8Encoding($false)))
Write-Log "下载并校验成功，本地版本已更新为 v$latest：$out"
if (-not $Auto) {
    Write-Host "已下载并校验通过：$out" -ForegroundColor Green
    Write-Host "本地版本记录已更新为 v$latest。" -ForegroundColor Green
} else {
    Add-Type -AssemblyName System.Windows.Forms
    [System.Windows.Forms.MessageBox]::Show("MiniOS v$latest 已下载完成并通过 SHA256 校验：`n$out", '更新完成', 'OK', 'Information') | Out-Null
}
exit 0
