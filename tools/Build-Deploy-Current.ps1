param(
    [string]$Target = 'E:\CinemaEngine',
    [string]$RuntimeRoot = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$HarnessVersion = 'CINEMA_SOURCE_OWNED_BUILD_DEPLOY_V3_R48N1R1_TOOLCHAIN_ISOLATION'
$ScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$PackageRoot = Split-Path -Parent $ScriptRoot
$Log = Join-Path $PackageRoot 'CANONICAL_BUILD_DEPLOY_LAST.log'
$Result = Join-Path $PackageRoot 'DEPLOY_RESULT.txt'
$TranscriptStarted = $false

function Write-Result([string]$Status, [int]$Code, [string]$Message, [string[]]$Extra = @()) {
    $lines = New-Object System.Collections.Generic.List[string]
    [void]$lines.Add("STATUS=$Status")
    [void]$lines.Add("HARNESS=$HarnessVersion")
    [void]$lines.Add("EXIT_CODE=$Code")
    [void]$lines.Add("MESSAGE=$Message")
    [void]$lines.Add("TIMESTAMP=$((Get-Date).ToString('yyyy-MM-dd HH:mm:ss'))")
    [void]$lines.Add("LOG=$Log")
    foreach ($x in $Extra) { if (-not [string]::IsNullOrWhiteSpace($x)) { [void]$lines.Add($x) } }
    $lastWriteError = ''
    for ($attempt = 1; $attempt -le 20; $attempt++) {
        try {
            Set-Content -LiteralPath $Result -Value $lines -Encoding ASCII -ErrorAction Stop
            return
        } catch {
            $lastWriteError = $_.Exception.Message
            if ($attempt -lt 20) { Start-Sleep -Milliseconds 250 }
        }
    }
    throw "Result file write failed after 20 attempts: $Result :: $lastWriteError"
}
function Finish([int]$Code) {
    if ($script:TranscriptStarted) { try { Stop-Transcript | Out-Null } catch {} }
    exit $Code
}
function Fail([string]$Message, [int]$Code = 20) {
    Write-Host "[FAIL] $Message" -ForegroundColor Red
    try { Write-Result 'FAIL' $Code $Message @('SKYRIM_TEST_ALLOWED=NO') } catch {}
    Finish $Code
}
function Hash-File([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Get-CacheValue([string]$CachePath, [string]$Key) {
    if (-not (Test-Path -LiteralPath $CachePath -PathType Leaf)) { return '' }
    $escaped = [Regex]::Escape($Key)
    $m = Select-String -LiteralPath $CachePath -Pattern ("^" + $escaped + ":[^=]+=(.*)$") | Select-Object -First 1
    if ($null -eq $m) { return '' }
    return $m.Matches[0].Groups[1].Value.Trim()
}
function Parse-SourceIdentity([string]$CMakeLists) {
    $raw = Get-Content -LiteralPath $CMakeLists -Raw
    $id = [Regex]::Match($raw, 'set\(CINEMA_BUILD_ID\s+"([^"]+)"\s+CACHE\s+STRING\s+"Build identifier"\s+FORCE\)', [Text.RegularExpressions.RegexOptions]::IgnoreCase)
    $rev = [Regex]::Match($raw, 'set\(CINEMA_SOURCE_REVISION\s+"([^"]+)"\s+CACHE\s+STRING\s+"Source revision label"\s+FORCE\)', [Text.RegularExpressions.RegexOptions]::IgnoreCase)
    if (-not $id.Success -or -not $rev.Success) { throw 'Cannot parse authoritative CINEMA_BUILD_ID/CINEMA_SOURCE_REVISION from CMakeLists.txt.' }
    return [pscustomobject]@{ BuildId=$id.Groups[1].Value; Revision=$rev.Groups[1].Value }
}
function Binary-Contains([string]$Path, [string]$Needle) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    $ascii = [Text.Encoding]::ASCII.GetString($bytes)
    $unicode = [Text.Encoding]::Unicode.GetString($bytes)
    return ($ascii.Contains($Needle) -or $unicode.Contains($Needle))
}
function Binary-HasIdentity([string]$Path, [string]$BuildId, [string]$Revision) {
    return ((Binary-Contains $Path $BuildId) -and (Binary-Contains $Path $Revision))
}
function Test-ExclusiveWriteReady([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $true }
    try {
        $s = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
        $s.Close(); return $true
    } catch { return $false }
}
function Wait-ExclusiveWriteReady([string]$Path, [int]$Attempts = 20, [int]$DelayMs = 250) {
    for ($i=1; $i -le $Attempts; $i++) {
        if (Test-ExclusiveWriteReady $Path) { return $true }
        if ($i -lt $Attempts) { Start-Sleep -Milliseconds $DelayMs }
    }
    return $false
}
function Copy-WithRetry([string]$Source, [string]$Destination, [int]$Attempts = 20, [int]$DelayMs = 250) {
    $last = ''
    for ($i=1; $i -le $Attempts; $i++) {
        try {
            New-Item -ItemType Directory -Path (Split-Path -Parent $Destination) -Force | Out-Null
            Copy-Item -LiteralPath $Source -Destination $Destination -Force -ErrorAction Stop
            return
        } catch {
            $last = $_.Exception.Message
            if ($i -lt $Attempts) { Start-Sleep -Milliseconds $DelayMs }
        }
    }
    throw "Copy failed after $Attempts attempts: $Source -> $Destination :: $last"
}
function Remove-WithRetry([string]$Path, [int]$Attempts = 20, [int]$DelayMs = 250) {
    if (-not (Test-Path -LiteralPath $Path)) { return }
    $last = ''
    for ($i=1; $i -le $Attempts; $i++) {
        try { Remove-Item -LiteralPath $Path -Recurse -Force -ErrorAction Stop; return }
        catch { $last=$_.Exception.Message; if ($i -lt $Attempts) { Start-Sleep -Milliseconds $DelayMs } }
    }
    throw "Remove failed after $Attempts attempts: $Path :: $last"
}
function Find-Vs2022Environment {
    # Never use "latest" without a major-version fence: this machine can have
    # VS18 preview/Community beside the proven VS2022 Professional toolchain.
    foreach ($edition in @('Professional','Community','Enterprise','BuildTools')) {
        foreach ($pf in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
            if (-not $pf) { continue }
            $install = Join-Path $pf ("Microsoft Visual Studio\2022\" + $edition)
            foreach ($rel in @('Common7\Tools\VsDevCmd.bat','VC\Auxiliary\Build\vcvars64.bat')) {
                $cmd = Join-Path $install $rel
                if (Test-Path -LiteralPath $cmd -PathType Leaf) {
                    return [pscustomobject]@{ InstallRoot=[IO.Path]::GetFullPath($install); DevCmd=[IO.Path]::GetFullPath($cmd) }
                }
            }
        }
    }
    $vswhere = @()
    if (${env:ProgramFiles(x86)}) { $vswhere += (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe') }
    if ($env:ProgramFiles) { $vswhere += (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\Installer\vswhere.exe') }
    foreach ($v in $vswhere) {
        if (-not (Test-Path -LiteralPath $v -PathType Leaf)) { continue }
        try {
            $install = (& $v -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1)
            if ($install) {
                $install=$install.Trim()
                foreach ($rel in @('Common7\Tools\VsDevCmd.bat','VC\Auxiliary\Build\vcvars64.bat')) {
                    $cmd=Join-Path $install $rel
                    if (Test-Path -LiteralPath $cmd -PathType Leaf) {
                        return [pscustomobject]@{ InstallRoot=[IO.Path]::GetFullPath($install); DevCmd=[IO.Path]::GetFullPath($cmd) }
                    }
                }
            }
        } catch {}
    }
    return $null
}
function Import-VsEnvironment([string]$DevCmd) {
    $invoke = if ($DevCmd -match '(?i)vcvars64\.bat$') {
        'call "' + $DevCmd + '" >nul && set'
    } else {
        'call "' + $DevCmd + '" -no_logo -arch=x64 -host_arch=x64 >nul && set'
    }
    $cmdExe = $env:ComSpec
    if ([string]::IsNullOrWhiteSpace($cmdExe)) { $cmdExe = Join-Path $env:SystemRoot 'System32\cmd.exe' }
    if (-not (Test-Path -LiteralPath $cmdExe -PathType Leaf)) { throw "cmd.exe unavailable for VS environment import: $cmdExe" }
    $lines = & $cmdExe /d /s /c $invoke
    if ($LASTEXITCODE -ne 0) { throw "VS developer environment failed: $LASTEXITCODE" }
    foreach ($line in $lines) {
        $i = $line.IndexOf('=')
        if ($i -le 0) { continue }
        $name = $line.Substring(0,$i)
        $value = $line.Substring($i+1)
        [Environment]::SetEnvironmentVariable($name,$value,'Process')
    }
    if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'cl.exe unavailable after importing VS x64 environment.' }
    if (-not (Get-Command link.exe -ErrorAction SilentlyContinue)) { throw 'link.exe unavailable after importing VS x64 environment.' }
}
function Find-Ninja([string]$VsInstallRoot) {
    $p=Join-Path $VsInstallRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
    if (Test-Path -LiteralPath $p -PathType Leaf) { return [IO.Path]::GetFullPath($p) }
    $cmd=Get-Command ninja.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return ''
}
function Find-CMakeSuite([string]$VsInstallRoot) {
    $dir=Join-Path $VsInstallRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    $cmake=Join-Path $dir 'cmake.exe'
    $ctest=Join-Path $dir 'ctest.exe'
    if ((Test-Path -LiteralPath $cmake -PathType Leaf) -and (Test-Path -LiteralPath $ctest -PathType Leaf)) {
        return [pscustomobject]@{ CMake=[IO.Path]::GetFullPath($cmake); CTest=[IO.Path]::GetFullPath($ctest) }
    }
    $c=Get-Command cmake.exe -ErrorAction SilentlyContinue
    $t=Get-Command ctest.exe -ErrorAction SilentlyContinue
    if ($c -and $t) { return [pscustomobject]@{ CMake=$c.Source; CTest=$t.Source } }
    return $null
}
function Find-VcpkgRoot([string]$VsInstallRoot) {
    $preferred=Join-Path $VsInstallRoot 'VC\vcpkg'
    if (Test-Path -LiteralPath (Join-Path $preferred 'scripts\buildsystems\vcpkg.cmake') -PathType Leaf) { return [IO.Path]::GetFullPath($preferred) }
    if ($env:VCPKG_ROOT -and (Test-Path -LiteralPath (Join-Path $env:VCPKG_ROOT 'scripts\buildsystems\vcpkg.cmake') -PathType Leaf)) { return [IO.Path]::GetFullPath($env:VCPKG_ROOT) }
    foreach ($root in @('C:\vcpkg','D:\vcpkg','E:\vcpkg')) {
        if (Test-Path -LiteralPath (Join-Path $root 'scripts\buildsystems\vcpkg.cmake') -PathType Leaf) { return [IO.Path]::GetFullPath($root) }
    }
    return ''
}
function Invoke-Checked([string]$Label, [scriptblock]$Action) {
    Write-Host "[$Label]" -ForegroundColor Cyan
    & $Action
    if ($LASTEXITCODE -ne 0) { throw "$Label failed with exit code $LASTEXITCODE" }
}
function Get-Mo2DllCopies([string]$RuntimeRootPath, [string]$Name) {
    $list = New-Object System.Collections.Generic.List[string]
    $primary = Join-Path $RuntimeRootPath ('SKSE\Plugins\' + $Name)
    if (Test-Path -LiteralPath $primary -PathType Leaf) { [void]$list.Add([IO.Path]::GetFullPath($primary)) }
    $modsDir = Split-Path -Parent $RuntimeRootPath
    if ((Split-Path -Leaf $modsDir) -ieq 'mods') {
        foreach ($mod in @(Get-ChildItem -LiteralPath $modsDir -Directory -ErrorAction SilentlyContinue)) {
            $p = Join-Path $mod.FullName ('SKSE\Plugins\' + $Name)
            if (Test-Path -LiteralPath $p -PathType Leaf) {
                $full=[IO.Path]::GetFullPath($p); if (-not $list.Contains($full)) { [void]$list.Add($full) }
            }
        }
        $mo2 = Split-Path -Parent $modsDir
        $overwrite = Join-Path $mo2 ('overwrite\SKSE\Plugins\' + $Name)
        if (Test-Path -LiteralPath $overwrite -PathType Leaf) {
            $full=[IO.Path]::GetFullPath($overwrite); if (-not $list.Contains($full)) { [void]$list.Add($full) }
        }
    }

    # R48N1: a manually installed SKSE plugin in the physical Skyrim Data tree
    # can survive every MO2-mod synchronization and still be the loaded module.
    # Include common Steam library locations in the same transactional backup /
    # hash / identity verification. Only existing files are touched.
    foreach ($gameData in @(
        'D:\SteamLibrary\steamapps\common\Skyrim Special Edition\Data',
        'E:\SteamLibrary\steamapps\common\Skyrim Special Edition\Data',
        'C:\Program Files (x86)\Steam\steamapps\common\Skyrim Special Edition\Data',
        'C:\Program Files\Steam\steamapps\common\Skyrim Special Edition\Data'
    )) {
        $direct = Join-Path $gameData ('SKSE\Plugins\' + $Name)
        if (Test-Path -LiteralPath $direct -PathType Leaf) {
            $full=[IO.Path]::GetFullPath($direct); if (-not $list.Contains($full)) { [void]$list.Add($full) }
        }
    }
    return @($list)
}
function Restore-Record($Record) {
    if ([bool]$Record.Existed) {
        Copy-WithRetry ([string]$Record.Backup) ([string]$Record.Path)
    } else {
        if (Test-Path -LiteralPath ([string]$Record.Path)) { Remove-WithRetry ([string]$Record.Path) }
    }
}

try { Write-Result 'RUNNING' 99 'Canonical build/deploy started; runtime is not yet verified.' @('SKYRIM_TEST_ALLOWED=NO') } catch {}
try { Start-Transcript -LiteralPath $Log -Force | Out-Null; $script:TranscriptStarted=$true } catch {}

try {
    $Root = [IO.Path]::GetFullPath($Target)
    if (-not (Test-Path -LiteralPath $Root -PathType Container)) { throw "Source root missing: $Root" }
    $CMakeLists = Join-Path $Root 'CMakeLists.txt'
    $Manifest = Join-Path $Root 'M1_SOURCE_MANIFEST_R48N7.sha256'
    $SourceVerifier = Join-Path $Root 'tools\Verify-M1Source.ps1'
    $CompileVerifier = Join-Path $Root 'tools\Verify-M1CompileSurface.ps1'
    foreach ($p in @($CMakeLists,$Manifest,$SourceVerifier,$CompileVerifier)) { if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Required source gate missing: $p" } }

    $Identity = Parse-SourceIdentity $CMakeLists


    Write-Host "[IDENTITY] $($Identity.BuildId)" -ForegroundColor Green
    Write-Host "[REVISION] $($Identity.Revision)" -ForegroundColor Green
    Write-Host '[POLICY] CMakeLists.txt is the only identity authority. BUILD_M1.cmd and CMakePresets identity strings are ignored.' -ForegroundColor Yellow

    $BuildDir = Join-Path $Root '_CanonicalBuild\r48n1-release'
    $OldCache = Join-Path $BuildDir 'CMakeCache.txt'
    $CachedRuntime = Get-CacheValue $OldCache 'CINEMA_DEV_RUNTIME_DIR'
    if ([string]::IsNullOrWhiteSpace($RuntimeRoot)) {
        if (-not [string]::IsNullOrWhiteSpace($CachedRuntime) -and (Test-Path -LiteralPath $CachedRuntime -PathType Container)) { $RuntimeRoot=$CachedRuntime }
        elseif (Test-Path -LiteralPath 'D:\Modding\MO2\mods\Cinema' -PathType Container) { $RuntimeRoot='D:\Modding\MO2\mods\Cinema' }
    }
    if ([string]::IsNullOrWhiteSpace($RuntimeRoot)) { throw 'Runtime root could not be resolved. Expected prior CINEMA_DEV_RUNTIME_DIR or D:\Modding\MO2\mods\Cinema.' }
    $RuntimeRoot=[IO.Path]::GetFullPath($RuntimeRoot)
    if (-not (Test-Path -LiteralPath $RuntimeRoot -PathType Container)) { throw "Runtime root missing: $RuntimeRoot" }
    Write-Host "[RUNTIME] $RuntimeRoot" -ForegroundColor Green

    # Source correctness before any build/runtime mutation.
    Invoke-Checked 'VERIFY SOURCE MANIFEST' { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $SourceVerifier -Root $Root -Manifest $Manifest }
    Invoke-Checked 'VERIFY COMPILE SURFACE' { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $CompileVerifier -Root $Root }

    $Vs=Find-Vs2022Environment
    if ($null -eq $Vs) { throw 'Visual Studio 2022 x64 developer environment not found. VS18/preview is intentionally rejected.' }
    Import-VsEnvironment $Vs.DevCmd
    $Cl=(Get-Command cl.exe -ErrorAction Stop).Source
    if (-not ([IO.Path]::GetFullPath($Cl)).StartsWith([IO.Path]::GetFullPath($Vs.InstallRoot), [StringComparison]::OrdinalIgnoreCase)) {
        throw "cl.exe escaped the selected VS2022 instance: $Cl"
    }
    $CMakeSuite=Find-CMakeSuite $Vs.InstallRoot
    if ($null -eq $CMakeSuite) { throw 'cmake.exe/ctest.exe not found for the selected VS2022 instance.' }
    $Ninja=Find-Ninja $Vs.InstallRoot
    if ([string]::IsNullOrWhiteSpace($Ninja)) { throw 'ninja.exe not found.' }
    $Vcpkg=Find-VcpkgRoot $Vs.InstallRoot
    if ([string]::IsNullOrWhiteSpace($Vcpkg)) { throw 'vcpkg root not found.' }
    $env:VCPKG_ROOT=$Vcpkg
    $env:VCPKG_VISUAL_STUDIO_PATH=$Vs.InstallRoot
    Write-Host "[VS2022] $($Vs.InstallRoot)"
    Write-Host "[DEVENV] $($Vs.DevCmd)"
    Write-Host "[CL] $Cl"
    Write-Host "[CMAKE] $($CMakeSuite.CMake)"
    Write-Host "[NINJA] $Ninja"
    Write-Host "[VCPKG] $Vcpkg"
    Write-Host "[VCPKG_VISUAL_STUDIO_PATH] $($env:VCPKG_VISUAL_STUDIO_PATH)"

    # Runtime lock preflight. Build is isolated, but deploy must not fail late because Skyrim still owns a DLL.
    $pluginNames=@('CinemaEngine.dll','BehindTheScene.dll','OCinema.dll')
    $PreCopies=@{}
    foreach ($name in $pluginNames) {
        $copies=@(Get-Mo2DllCopies $RuntimeRoot $name)
        $PreCopies[$name]=$copies
        foreach ($copy in $copies) {
            if (-not (Wait-ExclusiveWriteReady $copy)) { throw "Runtime/VFS DLL is locked before build: $copy. Close Skyrim/SKSE/CK/debugger and rerun." }
        }
    }

    # Canonical build: delete ONE known tree, configure ONE known tree, do not use stale presets, and DO NOT write into MO2.
    if (Test-Path -LiteralPath $BuildDir) {
        Write-Host "[CLEAN] Removing canonical build tree: $BuildDir" -ForegroundColor Yellow
        Remove-WithRetry $BuildDir 20 300
    }
    New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
    $toolchain=Join-Path $Vcpkg 'scripts\buildsystems\vcpkg.cmake'
    $overlay=Join-Path $Root 'cmake'
    $cfgArgs=@(
        '-S',$Root,
        '-B',$BuildDir,
        '-G','Ninja',
        '-DCMAKE_BUILD_TYPE=Release',
        ('-DCMAKE_CXX_COMPILER='+$Cl),
        ('-DCMAKE_TOOLCHAIN_FILE='+$toolchain),
        ('-DCMAKE_MAKE_PROGRAM='+$Ninja),
        '-DVCPKG_TARGET_TRIPLET=x64-windows-skse',
        '-DVCPKG_HOST_TRIPLET=x64-windows-skse',
        ('-DVCPKG_OVERLAY_TRIPLETS='+$overlay),
        '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded',
        '-DCINEMA_BUILD_SKSE_PLUGINS=ON',
        '-DCINEMA_BUILD_TESTS=ON',
        '-DCINEMA_DEV_RUNTIME_DIR='
    )
    Invoke-Checked 'CMAKE CONFIGURE CANONICAL' { & $CMakeSuite.CMake @cfgArgs }

    $Cache=Join-Path $BuildDir 'CMakeCache.txt'
    if (-not (Test-Path -LiteralPath $Cache -PathType Leaf)) { throw "Configure did not create cache: $Cache" }
    if ((Get-CacheValue $Cache 'CINEMA_BUILD_ID') -ne $Identity.BuildId) { throw 'Configured CINEMA_BUILD_ID does not match CMakeLists authoritative identity.' }
    if ((Get-CacheValue $Cache 'CINEMA_SOURCE_REVISION') -ne $Identity.Revision) { throw 'Configured CINEMA_SOURCE_REVISION does not match CMakeLists authoritative revision.' }
    $configuredRuntime=Get-CacheValue $Cache 'CINEMA_DEV_RUNTIME_DIR'
    if (-not [string]::IsNullOrWhiteSpace($configuredRuntime)) { throw "Build isolation failed: CINEMA_DEV_RUNTIME_DIR is not empty: $configuredRuntime" }
    $configuredCompiler=Get-CacheValue $Cache 'CMAKE_CXX_COMPILER'
    if ([string]::IsNullOrWhiteSpace($configuredCompiler)) { throw 'Configured CMAKE_CXX_COMPILER is empty.' }
    if (-not ([IO.Path]::GetFullPath($configuredCompiler)).StartsWith([IO.Path]::GetFullPath($Vs.InstallRoot), [StringComparison]::OrdinalIgnoreCase)) {
        throw "Configured compiler is not from selected VS2022 instance: $configuredCompiler"
    }
    Write-Host "[PASS] Configure identity exact; canonical build isolated from VS presets and MO2. compiler=$configuredCompiler" -ForegroundColor Green

    Invoke-Checked 'CMAKE BUILD CLEAN CANONICAL' { & $CMakeSuite.CMake --build $BuildDir --clean-first --parallel }
    Invoke-Checked 'CTEST' { & $CMakeSuite.CTest --test-dir $BuildDir --output-on-failure }

    # Source gates again after build: generated/build activity is not allowed to modify authoritative source.
    Invoke-Checked 'POST-BUILD SOURCE MANIFEST' { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $SourceVerifier -Root $Root -Manifest $Manifest }
    Invoke-Checked 'POST-BUILD COMPILE SURFACE' { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $CompileVerifier -Root $Root }

    $IdentityHeader=Join-Path $BuildDir 'generated\BuildIdentity.h'
    if (-not (Test-Path -LiteralPath $IdentityHeader -PathType Leaf)) { throw "Generated identity missing: $IdentityHeader" }
    $ih=Get-Content -LiteralPath $IdentityHeader -Raw
    if (-not $ih.Contains($Identity.BuildId) -or -not $ih.Contains($Identity.Revision)) { throw 'Generated BuildIdentity.h identity mismatch.' }
    $fpMatch=[Regex]::Match($ih,'kSourceFingerprint\s*=\s*"([0-9a-fA-F]{64})"')
    if (-not $fpMatch.Success) { throw 'Generated source fingerprint missing/invalid.' }
    $Fingerprint=$fpMatch.Groups[1].Value.ToLowerInvariant()

    $BuildArtifacts=@{}
    foreach ($name in $pluginNames) {
        $p=Join-Path $BuildDir $name
        if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Build artifact missing: $p" }
        if (-not (Binary-HasIdentity $p $Identity.BuildId $Identity.Revision)) { throw "Build artifact identity mismatch: $p" }
        if (-not (Binary-Contains $p $Fingerprint)) { throw "Build artifact fingerprint mismatch: $p" }
        $BuildArtifacts[$name]=$p
        Write-Host "[PASS] BUILD ARTIFACT $name sha256=$(Hash-File $p)" -ForegroundColor Green
    }

    $PackageData=Join-Path $BuildDir 'package\Data'
    if (-not (Test-Path -LiteralPath $PackageData -PathType Container)) { throw "Runtime package missing: $PackageData" }
    $packageFiles=@(Get-ChildItem -LiteralPath $PackageData -Recurse -File)
    if ($packageFiles.Count -lt 7) { throw "Runtime package unexpectedly small: $($packageFiles.Count) files." }
    foreach ($name in $pluginNames) {
        $pkg=Join-Path $PackageData ('SKSE\Plugins\'+$name)
        if (-not (Test-Path -LiteralPath $pkg -PathType Leaf)) { throw "Package DLL missing: $pkg" }
        if ((Hash-File $pkg) -ne (Hash-File $BuildArtifacts[$name])) { throw "Package/build hash mismatch: $name" }
    }
    Write-Host "[PASS] Package staged and verified: $($packageFiles.Count) files." -ForegroundColor Green

    # Transaction begins only after build/tests/identity/package have all passed.
    $backup=Join-Path $Root ('_PatchBackups\CANONICAL_DEPLOY_'+(Get-Date -Format 'yyyyMMdd_HHmmss'))
    New-Item -ItemType Directory -Path $backup -Force | Out-Null
    $records=New-Object System.Collections.Generic.List[object]
    $recorded=[System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    function Backup-Destination([string]$Path) {
        $full=[IO.Path]::GetFullPath($Path)
        if ($recorded.Contains($full)) { return }
        [void]$recorded.Add($full)
        $existed=Test-Path -LiteralPath $full -PathType Leaf
        $b=Join-Path $backup ('runtime\'+$records.Count+'\'+[IO.Path]::GetFileName($full))
        if ($existed) { Copy-WithRetry $full $b }
        [void]$records.Add([pscustomobject]@{Path=$full;Backup=$b;Existed=$existed})
    }

    $deployStarted=$false
    try {
        # Backup package destinations. Existing CinemaEngine.ini is deliberately preserved and therefore needs no copy/backup.
        foreach ($f in $packageFiles) {
            $rel=$f.FullName.Substring($PackageData.Length).TrimStart('\','/')
            $dest=Join-Path $RuntimeRoot $rel
            if ($rel -ieq 'SKSE\Plugins\CinemaEngine.ini' -and (Test-Path -LiteralPath $dest -PathType Leaf)) { continue }
            Backup-Destination $dest
            if ((Test-Path -LiteralPath $dest -PathType Leaf) -and -not (Wait-ExclusiveWriteReady $dest)) { throw "Runtime package destination locked: $dest" }
        }
        # Backup every existing MO2 duplicate of each DLL.
        foreach ($name in $pluginNames) {
            foreach ($copy in @($PreCopies[$name])) { Backup-Destination $copy }
        }
        $deployStarted=$true

        foreach ($f in $packageFiles) {
            $rel=$f.FullName.Substring($PackageData.Length).TrimStart('\','/')
            $dest=Join-Path $RuntimeRoot $rel
            if ($rel -ieq 'SKSE\Plugins\CinemaEngine.ini' -and (Test-Path -LiteralPath $dest -PathType Leaf)) {
                Write-Host '[PRESERVE] Existing live CinemaEngine.ini' -ForegroundColor Yellow
                continue
            }
            Copy-WithRetry $f.FullName $dest
            if ((Hash-File $dest) -ne (Hash-File $f.FullName)) { throw "Runtime package hash mismatch after copy: $rel" }
            Write-Host "[DEPLOY] $rel"
        }

        # Synchronize every discovered duplicate DLL to the exact verified build artifact.
        foreach ($name in $pluginNames) {
            $src=[string]$BuildArtifacts[$name]
            $srcHash=Hash-File $src
            $copies=@(Get-Mo2DllCopies $RuntimeRoot $name)
            foreach ($copy in $copies) {
                Backup-Destination $copy
                if (-not (Wait-ExclusiveWriteReady $copy)) { throw "VFS DLL became locked during deploy: $copy" }
                if ((Hash-File $copy) -ne $srcHash) { Copy-WithRetry $src $copy }
                if ((Hash-File $copy) -ne $srcHash) { throw "VFS DLL hash mismatch: $copy" }
                if (-not (Binary-HasIdentity $copy $Identity.BuildId $Identity.Revision)) { throw "VFS DLL identity mismatch: $copy" }
                if (-not (Binary-Contains $copy $Fingerprint)) { throw "VFS DLL fingerprint mismatch: $copy" }
                Write-Host "[PASS] VFS $name :: $copy" -ForegroundColor Green
            }
        }

        # Final primary runtime/package verification.
        foreach ($f in $packageFiles) {
            $rel=$f.FullName.Substring($PackageData.Length).TrimStart('\','/')
            $dest=Join-Path $RuntimeRoot $rel
            if ($rel -ieq 'SKSE\Plugins\CinemaEngine.ini') {
                if (-not (Test-Path -LiteralPath $dest -PathType Leaf)) { throw 'CinemaEngine.ini missing after deploy.' }
                continue
            }
            if (-not (Test-Path -LiteralPath $dest -PathType Leaf)) { throw "Runtime file missing after deploy: $rel" }
            if ((Hash-File $dest) -ne (Hash-File $f.FullName)) { throw "Final runtime/package mismatch: $rel" }
        }
        foreach ($name in $pluginNames) {
            $runtimeDll=Join-Path $RuntimeRoot ('SKSE\Plugins\'+$name)
            if (-not (Binary-HasIdentity $runtimeDll $Identity.BuildId $Identity.Revision)) { throw "Primary runtime identity mismatch: $name" }
            if (-not (Binary-Contains $runtimeDll $Fingerprint)) { throw "Primary runtime fingerprint mismatch: $name" }
        }

        $dllHash=Hash-File ([string]$BuildArtifacts['CinemaEngine.dll'])
        $resultLines=@(
            ('BUILD_ID='+$Identity.BuildId),
            ('REVISION='+$Identity.Revision),
            ('SOURCE_FINGERPRINT='+$Fingerprint),
            ('SOURCE_ROOT='+$Root),
            ('BUILD_DIR='+$BuildDir),
            ('RUNTIME_ROOT='+$RuntimeRoot),
            ('CINEMAENGINE_SHA256='+$dllHash),
            ('BACKUP='+$backup)
        )
        foreach ($copy in @(Get-Mo2DllCopies $RuntimeRoot 'CinemaEngine.dll')) {
            $resultLines += ('CINEMAENGINE_COPY='+$copy+'|sha256='+(Hash-File $copy))
        }
        $resultLines += 'SKYRIM_TEST_ALLOWED=YES'
        Write-Result 'PASS' 0 'Canonical clean build/tests/identity passed; runtime package plus every discovered MO2/direct-Data DLL duplicate were transactionally synchronized.' $resultLines
        Write-Host '[PASS] CANONICAL BUILD + DEPLOY VERIFIED. Skyrim test is valid.' -ForegroundColor Green
    }
    catch {
        if ($deployStarted) {
            Write-Host "[ROLLBACK] $($_.Exception.Message)" -ForegroundColor Yellow
            $errs=New-Object System.Collections.Generic.List[string]
            for ($i=$records.Count-1; $i -ge 0; $i--) {
                try { Restore-Record $records[$i] } catch { [void]$errs.Add($_.Exception.Message) }
            }
            if ($errs.Count -gt 0) { throw ($_.Exception.Message + ' | ROLLBACK FAILED: ' + ($errs -join ' | ')) }
            throw ($_.Exception.Message + ' | runtime rollback=PASS')
        }
        throw
    }
}
catch {
    $msg=$_.Exception.Message
    Write-Host "[FAIL] $msg" -ForegroundColor Red
    try { Write-Result 'FAIL' 30 $msg @('SKYRIM_TEST_ALLOWED=NO') } catch {}
    Finish 30
}

Finish 0
