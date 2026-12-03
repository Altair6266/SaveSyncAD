param([Parameter(Mandatory=$true)][string]$SourceJson,
      [string]$Output=(Join-Path $PSScriptRoot '..\app\homebrew-catalog.txt'))
# Release preparation only. Reads an explicitly supplied local VitaHomebrewDB snapshot; no network.
$ErrorActionPreference='Stop'
$entries=Get-Content -LiteralPath $SourceJson -Raw | ConvertFrom-Json
$lines=[Collections.Generic.List[string]]::new()
$lines.Add('SSAD-HB-CATALOG 1')
$lines.Add('# VitaDB metadata via https://github.com/DrDecki/VitaHomebrewDB (MIT).')
$lines.Add('# Source SHA256: '+(Get-FileHash -LiteralPath $SourceJson -Algorithm SHA256).Hash)
$conflicts=0
foreach($group in ($entries | Where-Object { $_.titleid -cmatch '^[A-Za-z0-9_-]{1,15}$' -and [string]$_.type -match '^[1245]$' } | Group-Object -CaseSensitive titleid | Sort-Object Name -CaseSensitive)) {
    $types=@($group.Group.type | ForEach-Object {[string]$_} | Sort-Object -Unique)
    if($types.Count -ne 1){$conflicts++;continue}
    $lines.Add($group.Name+'='+$types[0])
}
if($lines.Count -le 3){throw 'No valid catalog entries'}
[IO.File]::WriteAllLines([IO.Path]::GetFullPath($Output),$lines,[Text.UTF8Encoding]::new($false))
Write-Output ('Entries: '+($lines.Count-3)+'; conflicting IDs omitted: '+$conflicts)
