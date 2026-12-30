[CmdletBinding()]
param(
	[Parameter(Mandatory = $true)][string]$Configuration,
	[Parameter(Mandatory = $true)][string]$DestinationFile
)

$ErrorActionPreference = 'Stop'

# ネイティブ DLL は vcxproj 側で作る。dotnet build でも通るよう、参照ではなくコピーで拾う。
$repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
$candidates = @(@(
	(Join-Path $repoRoot "x64\$Configuration\ff14dpsdll.dll"),
	(Join-Path $repoRoot "src\x64\$Configuration\ff14dpsdll.dll")
) | Where-Object { Test-Path -LiteralPath $_ })

if ($candidates.Count -eq 0) {
	# dotnet build ではネイティブ プロジェクトをビルドしないので、無くてもビルドは止めない。
	Write-Host "[CopyNativeDll] WARNING: ff14dpsdll.dll が見つかりません。ネイティブ プロジェクト (src\ff14dpsdll.vcxproj) をビルドしてください。"
	return
}

$source = $candidates | ForEach-Object { Get-Item -LiteralPath $_ } | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1

$destination = Get-Item -LiteralPath $DestinationFile -ErrorAction SilentlyContinue
if ($destination -and $destination.Length -eq $source.Length -and $destination.LastWriteTimeUtc -eq $source.LastWriteTimeUtc) {
	Write-Host "[CopyNativeDll] up to date: $DestinationFile"
	return
}

# 実行中のアプリが DLL を掴んでいることがあるので、少し待ってから再試行する。
for ($attempt = 1; $attempt -le 20; $attempt++) {
	try {
		Copy-Item -LiteralPath $source.FullName -Destination $DestinationFile -Force -ErrorAction Stop
		Write-Host "[CopyNativeDll] $($source.FullName) -> $DestinationFile"
		return
	}
	catch [System.IO.IOException] {
		if ($attempt -lt 20) {
			Start-Sleep -Milliseconds 250
			continue
		}
		# 出力先に DLL が既にあるなら、実行中のアプリに掴まれているだけ。ビルドは止めない。
		if (Test-Path -LiteralPath $DestinationFile) {
			Write-Host "[CopyNativeDll] WARNING: $DestinationFile を更新できませんでした（使用中）。アプリを終了して再ビルドすると最新になります。 $($_.Exception.Message)"
			return
		}
		throw
	}
}
