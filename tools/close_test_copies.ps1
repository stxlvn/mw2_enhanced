# Closes the game copies left from an earlier test run (a crashed copy keeps its window open, and a running copy
# holds its winmm.dll, its log and the game port). Only processes that live in the test root are touched: the
# owner's own game and any other iw4sp.exe are never closed here (run_test.ps1 watches for those).
# Usage: powershell -File close_test_copies.ps1 -Root D:\coop-test      Prints the ids it closed, one line.
param([string]$Root = 'D:\coop-test')
$closed = @()
# a test harness of an earlier run that is still waiting for its deadline would kill the game of this run when it comes (its own game was closed above, and a new one started within its idle wait)
# Only a harness of this game's copies: one whose -Dirs folders hold iw4sp.exe / iw4x-sp.exe. Other projects' harnesses are also called run_test.ps1
# (the CoD4 session's tools/run_test.ps1 -Dirs D:\coop-test\cod4-a); matching the name alone stopped one of them on 2026-12-09.
function Test-Mw2Harness([string]$cmd) {
	$m = [regex]::Match($cmd, '-Dirs\s+"?([^"]+?)"?(\s+-|\s*$)')
	if (-not $m.Success) { return $false }
	foreach ($d in $m.Groups[1].Value.Split(',')) {
		$d = $d.Trim()
		if ($d -and ((Test-Path -LiteralPath (Join-Path $d 'iw4sp.exe')) -or (Test-Path -LiteralPath (Join-Path $d 'iw4x-sp.exe')))) { return $true }
	}
	return $false
}
Get-CimInstance Win32_Process -Filter "name='powershell.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.CommandLine -match 'run_test\.ps1' -and $_.ProcessId -ne $PID -and (Test-Mw2Harness $_.CommandLine) } | ForEach-Object {
	Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue
	"stopped an earlier test harness: " + $_.ProcessId
}
Get-Process iw4sp,iw4x-sp -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Root.TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase) } | ForEach-Object {
	Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
	$closed += $_.Id
}
if ($closed.Count) {
	Wait-Process -Id $closed -Timeout 20 -ErrorAction SilentlyContinue   # gone, its device too (see run_test.ps1's end)
	Start-Sleep -Seconds 3   # the files and the port are free a moment after the process is gone
	"closed test copies from an earlier run: " + ($closed -join ' ')
}
