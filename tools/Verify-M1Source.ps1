param(
    [Parameter(Mandatory=$true)][string]$Root,
    [Parameter(Mandatory=$true)][string]$Manifest
)
$ErrorActionPreference = 'Stop'
$rootPath = (Resolve-Path -LiteralPath $Root).Path
$manifestPath = (Resolve-Path -LiteralPath $Manifest).Path
$expected = @{}
foreach ($line in Get-Content -LiteralPath $manifestPath) {
    if ([string]::IsNullOrWhiteSpace($line) -or $line.StartsWith('#')) { continue }
    $parts = $line.Split('|', 2)
    if ($parts.Count -ne 2 -or $parts[0] -notmatch '^[0-9a-fA-F]{64}$') {
        Write-Host "[FAIL] Invalid source manifest line: $line"
        exit 31
    }
    $expected[$parts[1].Replace('\','/')] = $parts[0].ToLowerInvariant()
}

$controlled = New-Object 'System.Collections.Generic.HashSet[string]'
foreach ($relRoot in @('api','bts','cinema','ocinema','cmake','tests','tools')) {
    $abs = Join-Path $rootPath $relRoot
    if (-not (Test-Path -LiteralPath $abs)) {
        Write-Host "[FAIL] Missing controlled root: $relRoot"
        exit 32
    }
    Get-ChildItem -LiteralPath $abs -Recurse -File | ForEach-Object {
        $rel = $_.FullName.Substring($rootPath.Length).TrimStart([char[]]@('\','/')).Replace('\','/')
        [void]$controlled.Add($rel)
    }
}
foreach ($rel in @('CMakeLists.txt','CMakePresets.json','BUILD_M1.cmd','vcpkg.json','vcpkg-configuration.json','THIRD_PARTY_NOTICES.md')) {
    $abs = Join-Path $rootPath $rel
    if (Test-Path -LiteralPath $abs) { [void]$controlled.Add($rel) }
}

foreach ($rel in $expected.Keys) {
    $abs = Join-Path $rootPath ($rel.Replace('/','\'))
    if (-not (Test-Path -LiteralPath $abs -PathType Leaf)) {
        Write-Host "[FAIL] Missing canonical M1 source file: $rel"
        exit 33
    }
    $actual = (Get-FileHash -LiteralPath $abs -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected[$rel]) {
        Write-Host "[FAIL] M1 source mismatch: $rel"
        Write-Host "       expected=$($expected[$rel])"
        Write-Host "       actual  =$actual"
        exit 34
    }
}
foreach ($rel in $controlled) {
    if (-not $expected.ContainsKey($rel)) {
        Write-Host "[FAIL] Unexpected file in controlled M1 source tree: $rel"
        exit 35
    }
}
if ($controlled.Count -ne $expected.Count) {
    Write-Host "[FAIL] Controlled source count mismatch expected=$($expected.Count) actual=$($controlled.Count)"
    exit 36
}

# Explicit rejected-worktree signatures: fail before a long CommonLib build.
$badPatterns = @(
    'OwnsTFC()',
    'ModeActive()',
    'PoseCommitCount()',
    'StaleWriterRejectCount()',
    'StartIssueCount()',
    'EndIssueCount()',
    'BeginObservationCount()',
    'EndObservationCount()',
    'SmokeToggleCount()',
    'BeforePump()',
    'AfterPump()'
)
foreach ($relRoot in @('cinema/src','cinema/include','bts/src','ocinema/src')) {
    $abs = Join-Path $rootPath $relRoot
    Get-ChildItem -LiteralPath $abs -Recurse -File -Include *.cpp,*.h,*.hpp | ForEach-Object {
        $text = Get-Content -LiteralPath $_.FullName -Raw
        foreach ($pattern in $badPatterns) {
            if ($text.Contains($pattern)) {
                $rel = $_.FullName.Substring($rootPath.Length).TrimStart([char[]]@('\','/')).Replace('\','/')
                Write-Host "[FAIL] Rejected F3A/old-M1 signature '$pattern' found in $rel"
                exit 37
            }
        }
    }
}
Write-Host "[PASS] M1 source purity: $($expected.Count) controlled files byte-exact; rejected signatures absent; authoritative build identity is read from CMakeLists.txt by the build/deploy harness."
exit 0







