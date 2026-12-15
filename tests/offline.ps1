# Run after both builds. Uses generated samples and the mock DLL only.
$ErrorActionPreference = 'Stop'
$bin = (Resolve-Path (Join-Path $PSScriptRoot '..\build\win')).Path
$sampleDir = Join-Path $bin ('samples-' + [Guid]::NewGuid().ToString('N'))
function Invoke-TestProgram([string]$program, [string[]]$parameters) {
    & (Join-Path $bin $program) @parameters
    if ($LASTEXITCODE -ne 0) { throw "$program failed with exit code $LASTEXITCODE" }
}
Invoke-TestProgram 'source_test.exe' @()
Invoke-TestProgram 'check.exe' @('--backend')
Invoke-TestProgram 'make_fixtures.exe' @($sampleDir,'--all')
foreach ($name in 'hdz','hdz540','hdz1080','ntsc','pal') {
    $mode = if ($name.StartsWith('hdz')) {'hdz'} else {'analog'}
    Invoke-TestProgram 'check.exe' @($mode, "$sampleDir\$name.cs16", "$sampleDir\$name.bmp")
}
foreach ($name in 'hdz','hdz540') {
    Invoke-TestProgram 'hdz_scan_test.exe' @("$sampleDir\$name.cs16")
}
Invoke-TestProgram 'hdz_scan_test.exe' @("$sampleDir\hdz1080.cs16", '1080')
foreach ($case in 'mirror','miss','tone','cancel') {
    Invoke-TestProgram 'hdz_scan_test.exe' @("$sampleDir\hdz.cs16", $case)
}
Invoke-TestProgram 'hdz_scan_test.exe' @("$sampleDir\ntsc.cs16", 'analog')
foreach ($file in 'check.exe','scan_test.exe') {
    Copy-Item -LiteralPath (Join-Path $bin $file) -Destination (Join-Path $bin "mock\$file") -Force
}
Invoke-TestProgram 'mock\check.exe' @('mock-analog', "$sampleDir\ntsc.cs16", "$sampleDir\stream.bmp")
foreach ($test in @(@('pal','5800'),@('ntsc','5658'),@('pal','1'),@('ntsc','0'))) {
    $name = $test[0]
    Invoke-TestProgram 'mock\scan_test.exe' @('--mock', "$sampleDir\$name.cs16", $test[1])
}
Write-Output "Offline checks passed. Generated test data stays under $bin."
