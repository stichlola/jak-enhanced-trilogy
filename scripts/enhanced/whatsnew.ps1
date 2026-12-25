# Jak Enhanced Trilogy: what changed since the version installed, for the update question
# (launcher.ps1's window and ask.ps1's): the "New" and "Fixed" lists of every release between the two,
# from GitHub, as plain text. Nothing (an empty string) when it can't be read: the question is asked
# without it.
#   . whatsnew.ps1;  Get-WhatsNew v0.18.0 v0.20.0
function ConvertTo-ReleaseVersion([string]$tag) {
  $p = @((($tag -split '-')[0]).Trim().TrimStart('v') -split '\.') + @('0', '0', '0')
  return [version]($p[0..2] -join '.')
}

# the bullets of a release's notes under "## New" and "## Fixed", without the Markdown
function ConvertFrom-ReleaseNotes([string]$body) {
  $out = New-Object Collections.Generic.List[string]
  $section = $null
  foreach ($line in ($body -split "`r?`n")) {
    if ($line -match '^#+\s*(.*?)\s*$') {
      $section = if ($line -match '^##\s+(New|Fixed)\s*$') { $Matches[1] } else { $null }
      if ($section) { if ($out.Count) { $out.Add('') }; $out.Add($section.ToUpperInvariant()) }
      continue
    }
    if (-not $section -or -not $line.Trim()) { continue }
    $text = $line -replace '!\[[^\]]*\]\([^)]*\)', '' -replace '\[([^\]]*)\]\([^)]*\)', '$1' -replace '\*\*|`', ''
    if ($text -match '^\s*[-*]\s+(.*)$') { $text = [string][char]0x2022 + ' ' + $Matches[1] } else { $text = $text.Trim() }
    if ($text) { $out.Add($text) }
  }
  return ($out -join "`r`n")
}

function Get-WhatsNew([string]$mine, [string]$latest, [int]$timeout = 4) {
  try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    # (as bytes, read as UTF-8: Windows PowerShell takes the answer for Latin-1)
    $web = Invoke-WebRequest -UseBasicParsing -TimeoutSec $timeout -Uri 'https://api.github.com/repos/stichlola/jak-enhanced-trilogy/releases?per_page=30'
    $releases = [Text.Encoding]::UTF8.GetString($web.RawContentStream.ToArray()) | ConvertFrom-Json
    $from = ConvertTo-ReleaseVersion $mine
    $to = ConvertTo-ReleaseVersion $latest
    $found = @()
    foreach ($r in $releases) {
      if ($r.draft -or $r.prerelease) { continue }
      try { $v = ConvertTo-ReleaseVersion $r.tag_name } catch { continue }
      if ($v -gt $from -and $v -le $to) {
        $found += New-Object PSObject -Property @{ Version = $v; Tag = $r.tag_name; Text = (ConvertFrom-ReleaseNotes $r.body) }
      }
    }
    $found = @($found | Where-Object { $_.Text } | Sort-Object Version -Descending)
    $parts = foreach ($f in $found) {
      # (one version: its number is in the question already)
      if ($found.Count -gt 1) { "$($f.Tag)`r`n`r`n$($f.Text)" } else { $f.Text }
    }
    return (@($parts) -join "`r`n`r`n`r`n")
  } catch {
    return ''
  }
}
