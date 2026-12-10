# 用 MinGW gcc 构建并运行宿主测试。
#
# 活动对象测试通过 tests/stubs/qp_port.h 中的宿主移植层链接真实的 QP/C 框架源文件
#（与固件构建相同的文件），因此队列、事件池、发布与时间事件语义都是真实语义。
# 假件只存在于设备边界（模拟量输入 ops、TMP75 传输、Modbus 线路/定时器/临界区）
# 以及 FlashDB 链接边界（fdb_fake，针对真实厂商头文件编译）。
#
# 测试分层：日常迭代只需要 fast（应用层状态机 + 廉价纯逻辑）；
# boot 为启动集成，deep 为重的深水区用例，log 为日志白盒用例，full 为全部。
# 选层的触发表见 AGENTS.md「验证改动」。
#
# 用法：pwsh tests/run_host_tests.ps1 [-KeepExe] [-Suite fast|boot|deep|log|full] [-Clean]

param(
    [switch]$KeepExe,
    [ValidateSet('fast', 'boot', 'deep', 'log', 'full')]
    [string]$Suite = 'fast',
    # 清空 build/host/obj/ 的共享对象缓存（无缓存全量重编）。
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $root 'build\host'
New-Item -ItemType Directory -Force $outDir | Out-Null

$gcc = (Get-Command gcc -ErrorAction SilentlyContinue).Source
if ( -not $gcc ) {
    $gcc = 'C:\Users\HP\mingw64\bin\gcc.exe'
}
if ( -not (Test-Path $gcc) ) {
    throw "gcc not found; add C:\Users\HP\mingw64\bin to PATH"
}

$common = @('-std=c99', '-Wall', '-Wextra', '-Wno-unused-parameter')

# 包含顺序是有实际作用的：tests/stubs 必须排在首位，这样主机的 qp_port.h、
# elog.h 和 fdb_cfg.h 影子才能优先于固件头文件。
$inc = @(
    '-Itests/stubs',
    '-Iapp',
    '-Iboard/inc',
    '-Iboard/ports/qp',
    '-I../middleware/qp/qpc/include',
    '-I../library/interface/analog_input',
    '-I../library/protocol/modbus_slave/inc',
    '-I../library/device/tmp75/inc',
    '-I../library/device/sig24131/inc',
    '-I../middleware/flashDB/inc'
)

$qpSources = @(
    '../middleware/qp/qpc/src/qv/qv.c',
    '../middleware/qp/qpc/src/qf/qep_hsm.c',
    '../middleware/qp/qpc/src/qf/qf_act.c',
    '../middleware/qp/qpc/src/qf/qf_actq.c',
    '../middleware/qp/qpc/src/qf/qf_dyn.c',
    '../middleware/qp/qpc/src/qf/qf_mem.c',
    '../middleware/qp/qpc/src/qf/qf_ps.c',
    '../middleware/qp/qpc/src/qf/qf_qact.c',
    '../middleware/qp/qpc/src/qf/qf_qeq.c',
    '../middleware/qp/qpc/src/qf/qf_time.c'
)

$modbusSources = @(
    '../library/protocol/modbus_slave/src/modbus_slave.c',
    '../library/protocol/modbus_slave/src/modbus_slave_adu.c',
    '../library/protocol/modbus_slave/src/modbus_slave_crc.c',
    '../library/protocol/modbus_slave/src/modbus_slave_function_code.c',
    '../library/protocol/modbus_slave/src/modbus_slave_rtu.c'
)

$tests = @(
    @{
        Name = 'test_reg_map'
        Suite = 'fast'
        Sources = @('tests/test_reg_map.c',
                    'app/reg_map.c') + $modbusSources
        Extra = @()
    },
    @{
        Name = 'test_modbus_data'
        Suite = 'deep'
        Sources = @('tests/test_modbus_data.c',
                    'app/modbus_ao.c',
                    'app/reg_map.c',
                    'tests/stubs/fdb_fake.c',
                    'tests/stubs/modbus_port_fake.c',
                    'tests/stubs/host_support.c') + $qpSources + $modbusSources
        Extra = @()
    },
    @{
        Name = 'test_channel_ao'
        Suite = 'fast'
        Sources = @('tests/test_channel_ao.c',
                    'app/channel_ao.c',
                    'app/channel_filter.c',
                    'tests/stubs/analog_input_fake.c',
                    'tests/stubs/host_support.c') + $qpSources
        Extra = @()
    },
    @{
        # 白盒捕获测试：测试源 #include "channel_ao.c" 并自带 elog_* 捕获层，
        # 因此不链接 app/channel_ao.c；掩码 0x1 = ch0 输出、ch1 屏蔽（门控用例）。
        Name = 'test_channel_ao_log'
        Suite = 'log'
        Sources = @('tests/test_channel_ao_log.c',
                    'app/channel_filter.c',
                    'tests/stubs/analog_input_fake.c',
                    'tests/stubs/host_support.c') + $qpSources
        Extra = @('-DCHANNEL_AO_LOG_MASK=0x1')
    },
    @{
        # 同一测试源以节流档重编：钉死 N>1 的每 N 样点一行边界。
        Name = 'test_channel_ao_log_throttle'
        Suite = 'log'
        Sources = @('tests/test_channel_ao_log.c',
                    'app/channel_filter.c',
                    'tests/stubs/analog_input_fake.c',
                    'tests/stubs/host_support.c') + $qpSources
        Extra = @('-DCHANNEL_AO_LOG_MASK=0x1', '-DCHANNEL_AO_LOG_MEAS_N=3')
    },
    @{
        Name = 'test_cold_junction_ao'
        Suite = 'fast'
        Sources = @('tests/test_cold_junction_ao.c',
                    'app/cold_junction_ao.c',
                    '../library/device/tmp75/src/tmp75.c',
                    'tests/stubs/tmp75_port_fake.c',
                    'tests/stubs/host_support.c') + $qpSources
        Extra = @()
    },
    @{
        Name = 'test_modbus_ao'
        Suite = 'fast'
        Sources = @('tests/test_modbus_ao.c',
                    'app/modbus_ao.c',
                    'app/reg_map.c',
                    'tests/stubs/fdb_fake.c',
                    'tests/stubs/modbus_port_fake.c',
                    'tests/stubs/host_support.c') + $qpSources + $modbusSources
        Extra = @()
    },
    @{
        Name = 'test_boot'
        Suite = 'boot'
        Sources = @('tests/test_boot.c',
                    'app/channel_ao.c',
                    'app/channel_filter.c',
                    'app/cold_junction_ao.c',
                    'app/modbus_ao.c',
                    'app/reg_map.c',
                    '../library/device/tmp75/src/tmp75.c',
                    'tests/stubs/analog_input_fake.c',
                    'tests/stubs/modbus_port_fake.c',
                    'tests/stubs/tmp75_port_fake.c',
                    'tests/stubs/fdb_fake.c',
                    'tests/stubs/host_support.c') + $qpSources + $modbusSources
        Extra = @()
        Runs = @('1', '2')
    },
    @{
        Name = 'test_analog_input_convert'
        Suite = 'fast'
        Sources = @('tests/test_analog_input_convert.c',
                    '../library/interface/analog_input/analog_input_math.c')
        Extra = @()
    },
    @{
        Name = 'test_channel_filter'
        Suite = 'fast'
        Sources = @('tests/test_channel_filter.c',
                    'app/channel_filter.c')
        Extra = @()
    },
    @{
        # 同一测试源以总开关关闭重编：验证 push() 直通契约。
        Name = 'test_channel_filter_disabled'
        Suite = 'fast'
        Sources = @('tests/test_channel_filter.c',
                    'app/channel_filter.c')
        Extra = @('-DCHANNEL_FILTER_ENABLE=0')
        # 该宏也要施加给被测纯模块：放独立变体对象。
        LibExtra = @('-DCHANNEL_FILTER_ENABLE=0')
    }
)

# 对象复用：共享源只编译一次进 build/host/obj/，每个测试只编译自己的测试
# TU（Sources[0]，Extra 作用于它）再链接共享对象。-MMD -MP 依赖文件与对象
# 同名（后缀 .d），按时间戳失效；LibExtra（可选）把宏施加给该测试的非 TU
# 源，变体对象名携带宏标记（当前只有 test_channel_filter_disabled 用到）。

$objDir = Join-Path $root 'build\host\obj'
if ( $Clean ) {
    Remove-Item $objDir -Recurse -Force -ErrorAction SilentlyContinue
    if ( Test-Path $objDir ) {
        Write-Warning "object cache not cleared: $objDir"
    }
}
New-Item -ItemType Directory -Force $objDir | Out-Null

# 共享对象名由源文件名派生：不同路径的同名源会撞对象名，直接拒绝。
$baseSeen = @{}
foreach ( $t in $tests ) {
    # 表自检：Suite 取值合法；TU 是 tests/ 下与测试名对应的测试源。
    if ( @('fast', 'boot', 'deep', 'log') -notcontains $t.Suite ) {
        throw "bad Suite '$($t.Suite)' in $($t.Name)"
    }
    $tuBase = [System.IO.Path]::GetFileNameWithoutExtension($t.Sources[0])
    $tuOk = ($t.Sources[0] -like 'tests/*.c')
    $tuOk = $tuOk -and (($t.Name -eq $tuBase) -or $t.Name.StartsWith($tuBase + '_'))
    if ( -not $tuOk ) {
        throw "bad TU '$($t.Sources[0])' in $($t.Name)"
    }
    $list = @($t.Sources)
    for ( $i = 1; $i -lt $list.Count; ++$i ) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($list[$i])
        if ( $baseSeen.ContainsKey($base) -and ($baseSeen[$base] -ne $list[$i]) ) {
            throw "object name collision: $($baseSeen[$base]) vs $($list[$i])"
        }
        $baseSeen[$base] = $list[$i]
    }
}

# 由源路径与宏集合派生对象文件名：无宏时就是 <基名>.o。
function Get-ObjFile([string]$src, [string[]]$defines) {
    $base = [System.IO.Path]::GetFileNameWithoutExtension($src)
    if ( ($null -eq $defines) -or ($defines.Count -eq 0) ) {
        return "$base.o"
    }
    $tag = ($defines | ForEach-Object { $_.Substring(2) -replace '[^A-Za-z0-9]', '_' }) -join '+'
    return "$base.$tag.o"
}

# 对象失效判断：.d 第一条规则（主目标）列出的任何依赖缺失或新于对象即失效。
function Test-ObjStale([string]$objPath) {
    if ( -not (Test-Path $objPath) ) {
        return $true
    }
    $dPath = "$objPath.d"
    if ( -not (Test-Path $dPath) ) {
        return $true
    }
    $objTime = (Get-Item $objPath).LastWriteTimeUtc
    $flat = [System.IO.File]::ReadAllText($dPath) -replace "\\`r?`n", ' '
    $main = ($flat -split "`r?`n")[0]
    $cut = $main.IndexOf('.o:')
    if ( $cut -lt 0 ) {
        return $true
    }
    $deps = $main.Substring($cut + 3) -split '\s+' | Where-Object { $_ -ne '' }
    foreach ( $dep in $deps ) {
        $p = $dep -replace '\\ ', ' '
        if ( -not (Test-Path $p) ) {
            return $true
        }
        if ( (Get-Item $p).LastWriteTimeUtc -gt $objTime ) {
            return $true
        }
    }
    return $false
}

# 编译一个编译单元（源 + 宏 -> 对象），成功返回真。
function Compile-Unit([string]$src, [string[]]$defines, [string]$objPath) {
    & $gcc @common @inc @defines -MMD -MP -MF "$objPath.d" -c $src -o $objPath
    return ($LASTEXITCODE -eq 0)
}

# 分层选测：full 全部，其余只跑本层归属的测试。
if ( $Suite -eq 'full' ) {
    $selected = $tests
}
else {
    $selected = @($tests | Where-Object { $_.Suite -eq $Suite })
}
if ( $selected.Count -eq 0 ) {
    Write-Host "no tests in suite '$Suite'"
    exit 1
}

$failed = @()
$timing = @()
$built = @{}
$sharedRebuilt = 0
$sharedSec = 0.0
$wallSw = [System.Diagnostics.Stopwatch]::StartNew()
foreach ( $t in $selected ) {
    $exe = Join-Path $outDir "$($t.Name).exe"
    $list = @($t.Sources)
    $objPaths = @()
    $compileSec = 0.0
    $buildFailed = $false

    Write-Host "==> building $($t.Name)"

    # 测试 TU：每个测试一个对象，Extra 只作用于它。
    $tuPath = Join-Path $objDir "$($t.Name).o"
    if ( Test-ObjStale $tuPath ) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $ok = Compile-Unit $list[0] @($t.Extra) $tuPath
        $sw.Stop()
        $compileSec += $sw.Elapsed.TotalSeconds
        if ( -not $ok ) {
            $failed += $t.Name
            Write-Host ("    compile {0:N2}s FAILED" -f $compileSec)
            continue
        }
    }
    $objPaths += $tuPath

    # 共享对象：本次已验证为新的不重编。
    $libDefines = @()
    if ( $t.ContainsKey('LibExtra') ) {
        $libDefines = @($t.LibExtra)
    }
    for ( $i = 1; $i -lt $list.Count; ++$i ) {
        $objName = Get-ObjFile $list[$i] $libDefines
        $objPath = Join-Path $objDir $objName
        if ( -not $built.ContainsKey($objName) ) {
            if ( Test-ObjStale $objPath ) {
                $sw = [System.Diagnostics.Stopwatch]::StartNew()
                $ok = Compile-Unit $list[$i] $libDefines $objPath
                $sw.Stop()
                $compileSec += $sw.Elapsed.TotalSeconds
                $sharedSec += $sw.Elapsed.TotalSeconds
                $sharedRebuilt += 1
                if ( -not $ok ) {
                    $buildFailed = $true
                    break
                }
            }
            $built[$objName] = 1
        }
        $objPaths += $objPath
    }
    if ( $buildFailed ) {
        $failed += $t.Name
        Write-Host ("    compile {0:N2}s FAILED" -f $compileSec)
        continue
    }

    # 链接：任何对象新于可执行（或可执行缺失）就重链。
    $relink = -not (Test-Path $exe)
    if ( -not $relink ) {
        $exeTime = (Get-Item $exe).LastWriteTimeUtc
        foreach ( $o in $objPaths ) {
            if ( (Get-Item $o).LastWriteTimeUtc -gt $exeTime ) {
                $relink = $true
                break
            }
        }
    }
    if ( $relink ) {
        Write-Host "==> linking  $($t.Name)"
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $gcc @objPaths -o $exe
        $sw.Stop()
        $compileSec += $sw.Elapsed.TotalSeconds
        if ( $LASTEXITCODE -ne 0 ) {
            $failed += $t.Name
            Write-Host ("    compile {0:N2}s FAILED" -f $compileSec)
            continue
        }
    }

    # 没有 Runs 的测试只执行一次；test_boot 接受场景编号，
    # 因为 QP 注册表不会在同一进程内重建两次。
    $runs = @()
    if ( $t.ContainsKey('Runs') ) {
        $runs = $t.Runs
    }
    else {
        $runs = @('')
    }
    $runSec = 0.0
    foreach ( $r in $runs ) {
        Write-Host "==> running  $($t.Name)$(if ($r) { " scenario $r" })"
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        if ( $r -eq '' ) {
            & $exe
        }
        else {
            & $exe $r
        }
        $sw.Stop()
        $runSec += $sw.Elapsed.TotalSeconds
        if ( $LASTEXITCODE -ne 0 ) {
            $failed += "$($t.Name)$(if ($r) { "/$r" })"
        }
    }
    $runSec = [math]::Round($runSec, 2)
    $timing += [pscustomobject]@{
        Name    = $t.Name
        Compile = [math]::Round($compileSec, 2)
        Run     = $runSec
    }
    Write-Host ("    compile {0:N2}s  run {1:N2}s" -f $compileSec, $runSec)
}
$wallSw.Stop()

# 逐测试成本一览（持续观察编译/运行成本）。注意：compile 含触发的共享对象
# 编译与链接（首个用到者承担），不是测试的孤立成本。
Write-Host ''
Write-Host ("=== suite '$Suite' timing ===")
foreach ( $row in $timing ) {
    Write-Host ("{0,-32} compile {1,6:N2}s  run {2,5:N2}s" -f $row.Name, $row.Compile, $row.Run)
}
$compileTotal = ($timing | Measure-Object -Property Compile -Sum).Sum
$runTotal = ($timing | Measure-Object -Property Run -Sum).Sum
$wallSec = [math]::Round($wallSw.Elapsed.TotalSeconds, 2)
Write-Host ("compile total {0:N2}s  run total {1:N2}s  wall {2:N2}s" -f $compileTotal, $runTotal, $wallSec)
Write-Host ("shared objects rebuilt: {0} ({1:N2}s)" -f $sharedRebuilt, $sharedSec)

if ( -not $KeepExe ) {
    Remove-Item (Join-Path $outDir '*.exe') -ErrorAction SilentlyContinue
}

if ( $failed.Count -gt 0 ) {
    Write-Host "FAILED: $($failed -join ', ')"
    exit 1
}
Write-Host 'ALL HOST TESTS PASSED'
