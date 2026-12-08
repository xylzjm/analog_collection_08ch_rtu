<#
    bench_burst.ps1 —— 手动触发一次通道配置下发，制造 SIG24131 的 SPI 突发供 PXView 抓波形。

    每次突发 = 4 帧 SPI（写 CONF0/CONF1 + 回读 x2）。默认把当前速率码原样写回：
    通道处于配置失败态（applied=0）时走重试路径，照样触发下发且**不写 flash**；
    通道已配置成功（applied=1）时同值写是空操作，必须用 -Rate 改值强制下发
    （会固化一次参数区）。

    用法（仓库根目录，CH340=COM5、9600 8N1、从站 1）：
        pwsh .\tests\bench_burst.ps1                            # ch2 单发
        pwsh .\tests\bench_burst.ps1 -Ch 5                      # 换你探的那路 CS
        pwsh .\tests\bench_burst.ps1 -Repeat 5 -IntervalMs 200  # 连发（无触发采集时兜底）
        pwsh .\tests\bench_burst.ps1 -Rate 12                   # 改速率码强制下发（写一次 flash）
#>
param(
    [int]$Ch = 2,             # 0 基通道号
    [int]$Repeat = 1,         # 突发次数
    [int]$IntervalMs = 200,   # 突发间隔（ms）
    [int]$Rate = -1,          # 速率码 0..12；-1 = 保持现值（不写 flash）
    [string]$Port = 'COM5',
    [int]$Slave = 1
)

$ErrorActionPreference = 'Stop'
$mbpoll = 'C:\Program Files\MBPoll\mbpoll.exe'
$reg = $Ch * 16 + 1           # 速率码寄存器 = 通道块基址 n*16 + 1（0 基 PDU）

function Invoke-Mb {
    param([string[]]$MbArgs)
    $out = & $mbpoll -m rtu -a $Slave -b 9600 -d 8 -s 1 -P none -1 -o 1 @MbArgs 2>&1
    if ($LASTEXITCODE -ne 0) {
        $out | ForEach-Object { Write-Host "$_" }
        throw "mbpoll 退出码 $LASTEXITCODE"
    }
    return ($out | ForEach-Object { "$_" })
}

# 链路自检 + 读回当前速率码
$rd = (Invoke-Mb @('-t', '4', '-0', '-r', "$reg", '-c', '1', $Port)) -join "`n"
$m = [regex]::Match($rd, "\[$reg\]:\s+(\d+)")
if (-not $m.Success) { throw "读回解析失败：`n$rd" }
$cur = [int]$m.Groups[1].Value
$val = if ($Rate -ge 0) { $Rate } else { $cur }
Write-Host ("链路 OK：ch{0} 速率码 {1} -> {2}，突发 {3} 次（间隔 {4} ms）" -f $Ch, $cur, $val, $Repeat, $IntervalMs)

for ($i = 1; $i -le $Repeat; $i++) {
    $null = Invoke-Mb @('-t', '4', '-0', '-r', "$reg", $Port, "$val")
    Write-Host (">> 突发 {0}/{1} 已发出（RTT 应出现 ch{2} 的 cfg write 日志）" -f $i, $Repeat, $Ch)
    if ($i -lt $Repeat) { Start-Sleep -Milliseconds $IntervalMs }
}
