# 一键：编译 -> 卸载旧版 -> 安装新版。改完界面参数直接跑这个看效果。
#
#   .\reinstall.ps1           编译、卸载、安装（保留 settings.conf）
#   .\reinstall.ps1 -Fresh    同上，但连同 settings.conf 一起删掉
#   .\reinstall.ps1 -NoBuild  跳过编译，直接重装现有产物
#
# 装完总会生成一个安装包（make-package.ps1），放在 dist\test\ 下，名字里带构建时间和提交号。
#
# -Fresh 的用处：改代码里的**默认值**（例如 border.width、drawer.bottom_active_thickness）
# 时，已存在的 settings.conf 会覆盖掉新默认值，看不到效果。加 -Fresh 才能验证默认值。
param(
    [switch]$Fresh,
    [switch]$NoBuild,
    [string]$BuildDir = $env:WINDOWMARK_BUILD_DIR
)

$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

if (!$BuildDir) { $BuildDir = 'build/current' }
$release = Join-Path $BuildDir 'Release'
# 安装和卸载都是 WindowMark.exe 自己的模式（--install / --uninstall），没有单独的
# 安装程序 exe 了：发布包顶层只有一个 exe。
$setup = Join-Path $release 'WindowMark.exe'
$installDir = Join-Path $env:LOCALAPPDATA 'Programs\WindowMark'
$installedExe = Join-Path $installDir 'WindowMark.exe'
$settings = Join-Path $env:LOCALAPPDATA 'Programs/WindowMark/settings.conf'

function Step($text) {
    Write-Host ''
    Write-Host "=== $text ===" -ForegroundColor Cyan
}

# cmake 通常随 Visual Studio 一起装，但不保证在 PATH 里（取决于装了哪些组件），
# 所以找不到就去 VS 的安装目录里翻，翻不到再给一句能照做的提示。
function Find-CMake {
    $c = Get-Command cmake -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $root = & $vswhere -latest -products * -property installationPath 2>$null
        if ($root) {
            $p = Join-Path $root 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
            if (Test-Path $p) { return $p }
        }
    }
    foreach ($base in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
        if (-not $base) { continue }
        $hit = Get-ChildItem -Path (Join-Path $base 'Microsoft Visual Studio') -Filter cmake.exe `
            -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}

# ---- 1. 编译 ----
if (-not $NoBuild) {
    Step '编译'
    $cmake = Find-CMake
    if (-not $cmake) {
        Write-Host '找不到 cmake。请安装 Visual Studio 并勾选「使用 C++ 的桌面开发」工作负载，' -ForegroundColor Red
        Write-Host '或者单独装 CMake 并加入 PATH。' -ForegroundColor Red
        exit 1
    }
    Write-Host "cmake: $cmake"
    Set-Alias cmake $cmake -Scope Script
    # 反斜杠体检：/WX 拦得住非法转义，拦不住碰巧合法的（"C:\new" 里的 \n）
    $py = Get-Command python -EA SilentlyContinue
    if ($py) {
        $esc = & $py.Source (Join-Path $PSScriptRoot 'tools\check-escapes.py') 2>&1
        if ($LASTEXITCODE -ne 0) {
            $esc | ForEach-Object { Write-Host $_ -ForegroundColor Red }
            Write-Host '转义检查未通过，没有编译。' -ForegroundColor Red
            exit 1
        }
    }

    cmake -S . -B $BuildDir -A x64 | Out-Null
    # 只把 error/warning 打出来，成功时保持安静
    $log = cmake --build $BuildDir --config Release --parallel 2>&1
    $problems = $log | Select-String -Pattern ' error |: error|: warning| warning '
    if ($problems) {
        $problems | ForEach-Object { Write-Host $_ -ForegroundColor Red }
    }
    if ($LASTEXITCODE -ne 0) {
        Write-Host '编译失败，没有安装。' -ForegroundColor Red
        exit 1
    }
    # 开了 /WX 之后警告本来就会让编译失败；这里再兜一层，
    # 免得哪天有人关掉 /WX，脚本又开始睁眼说瞎话。
    if ($problems) {
        Write-Host '编译有警告，没有安装。' -ForegroundColor Red
        exit 1
    }
    Write-Host '编译通过（零错误零警告）' -ForegroundColor Green

    Step '单元测试'
    & (Join-Path $release 'windowmark_core_tests.exe')
    if ($LASTEXITCODE -ne 0) {
        Write-Host '测试失败，没有安装。' -ForegroundColor Red
        exit 1
    }
}

if (-not (Test-Path $setup)) {
    Write-Host "找不到 $setup，先跑一次不带 -NoBuild 的。" -ForegroundColor Red
    exit 1
}

# 卸载会关掉自启动，而这里是升级不是卸载——先记下来，装完再传回去。
#
# 判据和程序里那套一致：Run 键里有命令，且 StartupApproved 没有否决它。少看一边都会
# 得出错的结论（否决字节会盖过 Run 键）。
$autoStartWasOn = $false
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$approvedKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'
$runValue = (Get-ItemProperty $runKey -ErrorAction SilentlyContinue).WindowMark
if ($runValue) {
    $approval = (Get-ItemProperty $approvedKey -ErrorAction SilentlyContinue).WindowMark
    # 没有批准记录 = 没被否决；有的话看第一个字节的最低位，1 表示被禁用。
    $autoStartWasOn = (-not $approval) -or (($approval[0] -band 1) -eq 0)
}
Write-Host ("自启动当前状态：{0}" -f $(if ($autoStartWasOn) { '开' } else { '关' }))

# ---- 2. 卸载旧版 ----
Step '卸载旧版'

# 卸载器会关掉开机自启动，这对真正的卸载是对的；但这个脚本是「卸载再装回来」，
# 用户的自启动设置不该被当成开发流程的耗材。先记下来，装完再恢复。
# （踩过：这一轮反复 reinstall 把用户的自启动清掉了几十次，事件日志显示它本来是好的。）
$autoStartRunKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$autoStartWasOn = $false
try {
    $v = (Get-ItemProperty -Path $autoStartRunKey -Name 'WindowMark' -EA Stop).WindowMark
    $autoStartWasOn = -not [string]::IsNullOrWhiteSpace($v)
} catch {}
if ($autoStartWasOn) { Write-Host '开机自启动当前是开的，装完会恢复' }

if (Test-Path $installedExe) {
    # /Purge 连用户数据一起删；不加则保留 settings.conf
    $args = if ($Fresh) { @('--uninstall', '/S', '/Purge') } else { @('--uninstall', '/S') }
    $p = Start-Process -FilePath $installedExe -ArgumentList $args -PassThru
    if (-not $p.WaitForExit(60000)) {
        Write-Host '卸载超时。' -ForegroundColor Red
        exit 1
    }
    $kept = if ($Fresh) { '配置已清除' } else { '配置已保留' }
    switch ($p.ExitCode) {
        0 { Write-Host "卸载完成，$kept" }
        6 { Write-Host "卸载完成（有残留项，通常是程序还被占用），$kept" -ForegroundColor Yellow }
        default {
            Write-Host "卸载失败，退出码 $($p.ExitCode)" -ForegroundColor Red
            exit 1
        }
    }
} else {
    Write-Host '没有已安装的版本，跳过'
    if ($Fresh -and (Test-Path $settings)) {
        Remove-Item $settings -Force
        Write-Host '已删除 settings.conf'
    }
}

# 卸载是异步的：它把自己拷到 %TEMP% 再从那儿干活，所以上面那个进程早就退了，真正在删
# 目录的是临时副本。等安装目录真的消失，再等进程和互斥量——互斥量释放比进程消失还晚一点，
# 没等够的话新装的实例会以为「已经在跑了」直接退出，安装就报启动失败（退出码 7）。
for ($i = 0; $i -lt 60; $i++) {
    if (-not (Test-Path $installDir)) { break }
    Start-Sleep -Milliseconds 250
}
for ($i = 0; $i -lt 40; $i++) {
    if (-not (Get-Process -Name WindowMark -ErrorAction SilentlyContinue)) { break }
    Start-Sleep -Milliseconds 250
}
Start-Sleep -Milliseconds 1200

# ---- 3. 安装新版 ----
Step '安装新版'
# 把卸载前的自启动状态显式传回去，别让安装器去读那个刚被卸载器清空的状态。
$setupArgs = @('--install', '/S')
$setupArgs += $(if ($autoStartWasOn) { '/StartWithWindows' } else { '/NoStartWithWindows' })
$p = Start-Process -FilePath $setup -ArgumentList $setupArgs -PassThru
if (-not $p.WaitForExit(60000)) {
    Write-Host '安装超时。' -ForegroundColor Red
    exit 1
}
if ($p.ExitCode -eq 7) {
    # 7 = 文件都装好了，只是没能拉起进程。自己拉一次就行。
    Write-Host '文件已安装，进程未自动启动，正在手动拉起...' -ForegroundColor Yellow
    Start-Process $installedExe
} elseif ($p.ExitCode -ne 0) {
    Write-Host "安装失败，退出码 $($p.ExitCode)" -ForegroundColor Red
    exit 1
}

Start-Sleep -Milliseconds 2000
$proc = Get-Process -Name WindowMark -ErrorAction SilentlyContinue
if ($proc) {
    Write-Host "已安装并启动，pid $($proc.Id)" -ForegroundColor Green
} else {
    Write-Host '安装完成，但进程没起来。' -ForegroundColor Yellow
}

# 「我装的到底是不是刚编的那个」—— 直接把答案打出来，不用去开关于框
$installed = Join-Path $env:LOCALAPPDATA 'Programs\WindowMark\WindowMark.exe'
$stampFile = Join-Path $BuildDir 'generated/BuildStamp.h'
if (Test-Path $stampFile) {
    $m = Select-String -Path $stampFile -Pattern 'L"([^"]+)"'
    if ($m) { Write-Host ("构建时间: {0}" -f $m.Matches[0].Groups[1].Value) }
}
if ((Test-Path $installed) -and (Test-Path (Join-Path $release 'WindowMark.exe'))) {
    $same = (Get-FileHash $installed).Hash -eq (Get-FileHash (Join-Path $release 'WindowMark.exe')).Hash
    if ($same) {
        Write-Host "已安装的就是刚构建的那个（哈希一致）" -ForegroundColor Green
    } else {
        Write-Host "警告：已安装的和刚构建的不是同一个文件" -ForegroundColor Red
    }
}

if (Test-Path $settings) {
    Write-Host ''
    if ($autoStartWasOn) {
        $exe = Join-Path $env:LOCALAPPDATA 'Programs\WindowMark\WindowMark.exe'
        if (Test-Path $exe) {
            # 和 AutoStart.h 写的一模一样：先写命令，再清掉否决字节。
            Set-ItemProperty -Path $autoStartRunKey -Name 'WindowMark' -Value ('"' + $exe + '" --autostart')
            $approved = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'
            if (-not (Test-Path $approved)) { New-Item -Path $approved -Force | Out-Null }
            $bytes = New-Object byte[] 12
            $bytes[0] = 2
            Set-ItemProperty -Path $approved -Name 'WindowMark' -Value $bytes -Type Binary
            Write-Host '开机自启动已恢复'
        } else {
            Write-Host '开机自启动恢复失败：找不到安装后的 exe' -ForegroundColor Yellow
        }
    }

    Write-Host '当前生效的配置：'
    Get-Content $settings | Where-Object { $_ -match '^\s*[a-z]' } | ForEach-Object { Write-Host "  $_" }
}

# ---- 4. 安装包 ----
# 每次编译安装都留一个安装包：拿到别的机器上装、回头对比哪一版有问题，都用得上。
# 程序已经装好了，打包失败也要大声报出来，不能悄悄跳过。
Step '生成安装包'
& (Join-Path $PSScriptRoot 'make-package.ps1') -BuildDir $BuildDir
if ($LASTEXITCODE -ne 0) {
    Write-Host '安装包没有生成（程序本身已经装好了）。' -ForegroundColor Red
    exit 1
}
