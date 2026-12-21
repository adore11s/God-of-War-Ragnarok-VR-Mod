# ===========================================================================
#  GOD OF WAR RAGNAROK - VR MOD : installer / uninstaller
#
#  Called by the .cmd files in the GOWR_VR_MOD folder:
#    "Install VR mod.cmd"    ->  -Mode Install    (once: xinput1_4.dll next to GoWR.exe)
#    "Uninstall VR mod.cmd"  ->  -Mode Uninstall  (the mod's own files to the Recycle Bin)
#    "Copy my save.cmd"      ->  -Mode Save       (a COPY of the player's saves as a zip on the Desktop, to attach to a
#                                                  bug report; the saves themselves are only read, never changed)
#
#  The mod is a single file, xinput1_4.dll, next to GoWR.exe. Windows loads it into the game whichever way the game
#  is started (Steam, Epic, the exe) - nothing is injected and no game file is replaced or patched on disk. The mod
#  writes its own gowrvr.ini and gowrvr_logs folder next to GoWR.exe.
#
#  The uninstaller NEVER deletes anything for good: everything it removes goes to the Recycle Bin, and only from a
#  fixed list of the mod's own files - never an .exe, never a folder holding one, never the game folder itself or
#  anything outside it.
#
#  Kept ASCII only: Windows PowerShell 5.1 reads a script without a BOM in the ANSI code page.
# ===========================================================================
param([ValidateSet('Install', 'Uninstall', 'Save')][string]$Mode = 'Install')

$ErrorActionPreference = 'Stop'
$ModDir = Split-Path -Parent $PSScriptRoot
$Files = Join-Path $ModDir 'files'
$StateGame = Join-Path $ModDir 'game_dir.txt'            # where the mod was installed (for the uninstaller)
$StateSettings = Join-Path $ModDir 'settings_changed.txt' # settings.ini values this installer changed: KEY=original|set
$DllName = 'xinput1_4.dll'

# GoW 2018 v0.3.0 (owner 2026-11-15, playbook 28.6): as few key presses as possible. Choices take ONE key (no Enter);
# the window closes by itself after a clean run; it waits for a key only when there is something the player must read
# (a warning, an error, settings to set by hand).
$script:NeedRead = $false
function Say([string]$t) { Write-Host "   $t" }
function Warn([string]$t) { $script:NeedRead = $true; Write-Host "   [!] $t" -ForegroundColor Yellow }
function Bad([string]$t) { $script:NeedRead = $true; Write-Host "   [X] $t" -ForegroundColor Red }

# One key from $allowed (upper case), shown after the prompt. Other keys are ignored. Without a console (redirected
# input) it falls back to a typed answer + Enter.
function Read-Key([string]$prompt, [string[]]$allowed) {
    Write-Host "   $prompt " -NoNewline
    try {
        while ($true) {
            $c = ([string]([Console]::ReadKey($true).KeyChar)).ToUpper()
            if ($allowed -contains $c) { Write-Host $c; return $c }
        }
    } catch {
        while ($true) {
            $c = ([string](Read-Host)).Trim().ToUpper()
            if ($c.Length -gt 0 -and $allowed -contains $c.Substring(0, 1)) { return $c.Substring(0, 1) }
        }
    }
}

function Done([int]$code) {
    Write-Host ''
    if ($code -ne 0 -or $script:NeedRead) {
        Write-Host '   Press any key to close'
        try { [void][Console]::ReadKey($true) } catch { [void](Read-Host) }
        exit $code
    }
    try {
        for ($s = 10; $s -gt 0; $s--) {
            Write-Host "`r   Closing in $s s - press any key to close now " -NoNewline
            for ($i = 0; $i -lt 10; $i++) {
                if ([Console]::KeyAvailable) { [void][Console]::ReadKey($true); Write-Host ''; exit $code }
                Start-Sleep -Milliseconds 100
            }
        }
        Write-Host ''
    } catch { Start-Sleep -Seconds 10 }
    exit $code
}

function Banner([string]$title) {
    Write-Host ''
    Write-Host '  ================================================================'
    Write-Host "    $title"
    Write-Host '  ================================================================'
    Write-Host ''
}

# ---- the game folder ---------------------------------------------------------------------------------------------
function Test-GameDir([string]$d) { return $d -and (Test-Path -LiteralPath (Join-Path $d 'GoWR.exe')) }

function Find-GameDir {
    # 0. the mod's files were copied straight into the game folder: that folder (never another install)
    if (Test-GameDir $ModDir) { return (Resolve-Path -LiteralPath $ModDir).Path }
    # 1. this GOWR_VR_MOD folder sits inside the game folder (the normal way, see README)
    $parent = Split-Path -Parent $ModDir
    if (Test-GameDir $parent) { return (Resolve-Path -LiteralPath $parent).Path }
    # 2. where the last install went
    if (Test-Path -LiteralPath $StateGame) {
        $d = (Get-Content -LiteralPath $StateGame -Raw).Trim()
        if (Test-GameDir $d) { return (Resolve-Path -LiteralPath $d).Path }
    }
    # 3. Steam libraries (every folder under steamapps\common that holds GoWR.exe)
    $cands = @()
    try {
        $steam = (Get-ItemProperty -Path 'HKCU:\Software\Valve\Steam' -ErrorAction Stop).SteamPath
        if ($steam) {
            $libs = @($steam)
            $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
            if (Test-Path -LiteralPath $vdf) {
                foreach ($m in [regex]::Matches((Get-Content -LiteralPath $vdf -Raw), '"path"\s+"([^"]+)"')) {
                    $libs += ($m.Groups[1].Value -replace '\\\\', '\')
                }
            }
            foreach ($l in ($libs | Select-Object -Unique)) {
                $common = Join-Path $l 'steamapps\common'
                if (Test-Path -LiteralPath $common) {
                    foreach ($g in Get-ChildItem -LiteralPath $common -Directory -Filter 'God of War*' -ErrorAction SilentlyContinue) {
                        $cands += $g.FullName
                    }
                }
            }
        }
    } catch { }
    # 4. Epic Games Launcher installs
    $man = Join-Path $env:ProgramData 'Epic\EpicGamesLauncher\Data\Manifests'
    if (Test-Path -LiteralPath $man) {
        foreach ($f in Get-ChildItem -LiteralPath $man -Filter '*.item' -ErrorAction SilentlyContinue) {
            try { $j = Get-Content -LiteralPath $f.FullName -Raw | ConvertFrom-Json } catch { continue }
            if ($j.InstallLocation) { $cands += $j.InstallLocation }
        }
    }
    foreach ($c in $cands) { if (Test-GameDir $c) { return (Resolve-Path -LiteralPath $c).Path } }
    # 5. ask
    Warn 'Could not find God of War Ragnarok by itself.'
    Say 'Easiest fix: put this whole GOWR_VR_MOD folder INTO your God of War Ragnarok folder'
    Say '(the one that contains GoWR.exe) and run this again.'
    Write-Host ''
    $d = (Read-Host '   Or paste the God of War Ragnarok folder here and press Enter').Trim().Trim('"')
    if (Test-GameDir $d) { return (Resolve-Path -LiteralPath $d).Path }
    return $null
}

function Test-GameRunning { return [bool](Get-Process -Name 'GoWR' -ErrorAction SilentlyContinue) }

# ---- xinput1_4.dll -----------------------------------------------------------------------------------------------
# Ours = a gowrvr build (its log line "gowrvr <version> linked ..." is in the file). Anything else named
# xinput1_4.dll belongs to another mod / tool and is never overwritten or removed.
function Test-OurDll([string]$path) {
    $text = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($path))
    return $text.Contains('gowrvr ') -and $text.Contains('linked')
}

# ---- the Recycle Bin, with every check ---------------------------------------------------------------------------
Add-Type -AssemblyName Microsoft.VisualBasic

# Sends `path` to the Recycle Bin - never deletes for good. Refuses (and says so): anything outside the game folder,
# the game folder itself, an .exe, a folder that holds an .exe anywhere inside it.
function Send-ToRecycleBin([string]$path, [string]$game) {
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    $full = [IO.Path]::GetFullPath($path).TrimEnd('\')
    $g = [IO.Path]::GetFullPath($game).TrimEnd('\')
    if ($full -ieq $g -or -not $full.StartsWith($g + '\', [StringComparison]::OrdinalIgnoreCase)) {
        Warn "Not removed (not a file inside the game folder): $full"
        return $false
    }
    if (Test-Path -LiteralPath $full -PathType Leaf) {
        if ([IO.Path]::GetExtension($full) -ieq '.exe') { Warn "Not removed (a program file): $full"; return $false }
        [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteFile($full, 'OnlyErrorDialogs', 'SendToRecycleBin')
    } else {
        $exe = Get-ChildItem -LiteralPath $full -Recurse -Force -File -Filter '*.exe' -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($exe) { Warn "Not removed (it holds a program file, $($exe.Name)): $full"; return $false }
        [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteDirectory($full, 'OnlyErrorDialogs', 'SendToRecycleBin')
    }
    return $true
}

# ---- settings.ini ------------------------------------------------------------------------------------------------
function Read-Recorded {
    $rec = [ordered]@{}
    if (Test-Path -LiteralPath $StateSettings) {
        foreach ($l in Get-Content -LiteralPath $StateSettings) {
            $i = $l.IndexOf('=')
            if ($i -gt 0) { $rec[$l.Substring(0, $i)] = $l.Substring($i + 1) }
        }
    }
    return $rec
}

# Sets KEY=value in settings.ini keeping the line's comment (the game writes "Key=Value   ; Values: ..."); returns the
# old value, or $null if the key is absent.
function Set-IniValue([ref]$lines, [string]$key, [string]$value) {
    for ($i = 0; $i -lt $lines.Value.Count; $i++) {
        $m = [regex]::Match($lines.Value[$i], '^(' + [regex]::Escape($key) + '=)(\S*)(.*)$')
        if (-not $m.Success) { continue }
        $old = $m.Groups[2].Value
        $new = $value
        $rest = $m.Groups[3].Value
        if ($new.Length -lt $old.Length) { $new = $new.PadRight($old.Length) }
        elseif ($new.Length -gt $old.Length) {
            $spaces = $rest.Length - $rest.TrimStart(' ').Length
            $rest = $rest.Substring([Math]::Min($new.Length - $old.Length, [Math]::Max($spaces - 1, 0)))
        }
        $lines.Value[$i] = $m.Groups[1].Value + $new + $rest
        return $old
    }
    return $null
}

function Get-IniValue([string[]]$lines, [string]$key) {
    foreach ($l in $lines) {
        $m = [regex]::Match($l, '^' + [regex]::Escape($key) + '=(\S*)')
        if ($m.Success) { return $m.Groups[1].Value }
    }
    return $null
}

function Read-Ini([string]$path) {
    $raw = [IO.File]::ReadAllText($path)
    $nl = "`n"; if ($raw.Contains("`r`n")) { $nl = "`r`n" }
    return @{ Lines = [System.Collections.ArrayList]@($raw -split "`r?`n"); NewLine = $nl }
}

function Write-Ini([string]$path, $ini) {
    $text = ($ini.Lines -join $ini.NewLine)
    [IO.File]::WriteAllText($path, $text, (New-Object Text.UTF8Encoding $false))  # no BOM, like the game's own file
}

function Split-Recorded([string]$v) {
    $i = $v.IndexOf('|')
    if ($i -ge 0) { return @($v.Substring(0, $i), $v.Substring($i + 1)) }
    return @($v, $null)
}

function Restore-Settings([string]$game) {
    $ini = Join-Path $game 'settings.ini'
    $rec = Read-Recorded
    if ($rec.Count -eq 0 -or -not (Test-Path -LiteralPath $ini)) { return }
    $data = Read-Ini $ini
    $back = @()
    foreach ($k in $rec.Keys) {
        $orig, $set = Split-Recorded $rec[$k]
        $cur = Get-IniValue $data.Lines $k
        if ($null -ne $cur -and $null -ne $set -and $cur -eq $set) {  # still what the mod's setup set
            $lines = $data.Lines
            [void](Set-IniValue ([ref]$lines) $k $orig)
            $back += "$k $orig"
        } else {
            Say "settings.ini: $k left at $cur (changed by you since)"
        }
    }
    if ($back.Count -gt 0) { Say ('Game settings put back as they were: ' + ($back -join ', ')) }  # (one line, GoW 2018 v0.3.0)
    Write-Ini $ini $data
    [void](Send-ToRecycleBin ($ini + '.vrmod-backup') $game)
    [void](Send-ToRecycleBin $StateSettings $game)
}

# ---- the game's graphics settings for VR ---------------------------------------------------------------------------
# Ragnarok's settings.ini (next to GoWR.exe): DisplayMode Windowed, Vsync Off, FrameRateLimit 0 (off), FrameGen Off
# (generated frames are not rendered per eye), DynamicScalingMode Off, and the upscaler: DLSS (ScalerMethod NVIDA_DLSS -
# the game's own spelling - with the chosen ScalerQuality) or the game's TAA. The original values are recorded
# (settings_changed.txt) so the uninstaller puts them back while they are still what this set. Motion blur and HDR are
# not in settings.ini: they are listed for the player to set in the game.
# GoWR owner 2026-12-01 ("make the installer set game settings for preset "Low" and make dlss performance"): the graphics
# preset Low - PresetQuality Low AND its nine quality settings Low, as the game's own reset writes them (GoWR.exe
# FUN_140381840: the preset 0 with all nine qualities 0; the names: the preset table 0x14256e6a8 Low / Medium / High / Ultra /
# Custom, the quality table 0x14256e730 Low / Medium / High / Ultra). The game reads each quality setting from the file
# on its own (FUN_140920de0 .. its loader), so PresetQuality alone would leave the old qualities. DLSS (an NVIDIA card)
# at Performance - no preset question any more; TAA without DLSS.
$LowPresetKeys = @('TextureQuality', 'ModelQuality', 'AnsioQuality', 'LightingQuality', 'ShadowQuality', 'ReflectionQuality',
                   'AtmosphereQuality', 'OcclusionQuality', 'TesselationQuality')
function Set-VrGameSettings([string]$game) {
    $manual = @{
        'DisplayMode' = 'Display mode: Windowed'; 'Vsync' = 'VSync: Off'; 'FrameRateLimit' = 'Frame rate limit: Off'
        'FrameGen' = 'Frame generation: Off'; 'DynamicScalingMode' = 'Dynamic resolution scaling: Off'
        'ScalerMethod' = 'Upscaler'; 'ScalerQuality' = 'Upscaler quality'; 'PresetQuality' = 'Graphics preset: Low'
    }
    foreach ($k in $LowPresetKeys) { $manual[$k] = "$($k -replace 'Quality$', '' -replace 'Ansio', 'Anisotropic filtering' -replace 'Tesselation', 'Tessellation') quality: Low" }
    Write-Host ''
    Say 'GAME SETTINGS FOR VR'
    $nvidia = $false
    try {
        $nvidia = [bool](Get-CimInstance Win32_VideoController -ErrorAction Stop | Where-Object { $_.Name -match 'NVIDIA' })
    } catch { }
    if ($nvidia) { Say 'An NVIDIA graphics card was found - DLSS is recommended.' }
    else { Say 'No NVIDIA graphics card was found - DLSS needs one (NVIDIA RTX).' }
    $dlss = (Read-Key 'Are you going to use DLSS? Press Y or N:' @('Y', 'N')) -eq 'Y'
    $method = 'SMS_TAA'
    $quality = $null
    $qualityName = ''
    if ($dlss) {  # (2026-12-01: always Performance)
        $method = 'NVIDA_DLSS'
        $quality = 'Performance'
        $qualityName = 'Performance'
    }
    $want = [ordered]@{ 'DisplayMode' = 'Windowed'; 'Vsync' = 'Off'; 'FrameRateLimit' = '0'; 'FrameGen' = 'Off';
                        'DynamicScalingMode' = 'Off'; 'ScalerMethod' = $method }
    if ($dlss) { $want['ScalerQuality'] = $quality }
    $want['PresetQuality'] = 'Low'
    foreach ($k in $LowPresetKeys) { $want[$k] = 'Low' }
    $manual['ScalerMethod'] = $(if ($dlss) { 'Upscaler: NVIDIA DLSS' } else { 'Upscaler: TAA (DLSS off)' })
    $manual['ScalerQuality'] = "Upscaler quality: $qualityName"
    # the short words for the one summary line (GoW 2018 v0.3.0)
    $short = [ordered]@{ 'DisplayMode' = 'Windowed'; 'Vsync' = 'VSync off'; 'FrameRateLimit' = 'frame limit off';
                         'FrameGen' = 'frame generation off'; 'DynamicScalingMode' = 'dynamic resolution off'
                         'ScalerMethod' = $(if ($dlss) { 'DLSS' } else { 'TAA (DLSS off)' }); 'ScalerQuality' = $qualityName
                         'PresetQuality' = 'graphics preset Low' }

    $ini = Join-Path $game 'settings.ini'
    $failed = @()
    if (-not (Test-Path -LiteralPath $ini)) {
        Warn 'The game settings file (settings.ini) was not found - the game creates it the first time it runs.'
        Warn '(Or start the game once, close it, and run this installer again.)'
        $failed = @($want.Keys)
    } else {
        try {
            if (-not (Test-Path -LiteralPath ($ini + '.vrmod-backup'))) { Copy-Item -LiteralPath $ini -Destination ($ini + '.vrmod-backup') }
            $data = Read-Ini $ini
            $rec = Read-Recorded
            $lines = $data.Lines
            foreach ($k in $want.Keys) {
                $old = Set-IniValue ([ref]$lines) $k $want[$k]
                if ($null -eq $old) { $failed += $k; continue }
                # the first original is kept (a second install must not record the mod's own values as yours)
                $orig = $old.Trim()
                if ($rec.Contains($k)) { $orig = (Split-Recorded $rec[$k])[0] }
                $rec[$k] = "$orig|$($want[$k])"
            }
            Write-Ini $ini $data
            $out = foreach ($k in $rec.Keys) { "$k=$($rec[$k])" }
            Set-Content -LiteralPath $StateSettings -Value $out -Encoding ASCII
            # read back: the file really holds the values now
            $check = Read-Ini $ini
            foreach ($k in $want.Keys) {
                if ($failed -contains $k) { continue }
                if ((Get-IniValue $check.Lines $k) -ne $want[$k]) { $failed += $k }
            }
        } catch {
            Warn "The game settings could not be changed ($($_.Exception.Message))."
            $failed = @($want.Keys)
        }
    }
    $done = @($want.Keys | Where-Object { $failed -notcontains $_ })
    if ($done.Count -gt 0) {
        $parts = @($short.Keys | Where-Object { $done -contains $_ } | ForEach-Object { $short[$_] })
        Say ('Game settings set for VR: ' + (($parts -join ', ') -replace 'DLSS, ', 'DLSS '))
    }
    if ($failed.Count -gt 0) {
        Write-Host ''
        Warn 'These game settings could NOT be changed by the installer.'
        Warn 'Please set them yourself in the game (Settings -> Graphics / Display):'
        foreach ($k in $failed) { Warn "   - $($manual[$k])" }
    }
    # (Ragnarok keeps these two outside settings.ini: a list to set by hand = something to read, playbook 28.6 - the window waits)
    $script:NeedRead = $true
    Say 'Set these two yourself once in the game (Settings -> Graphics / Display): Motion blur 0, HDR Off'
}

# ---- the mod's own starting choices (owner 2026-12-01: AFR is not in the VR settings panel any more) ----------------
# Native rendering (both eyes every frame) is the default. A new gowrvr.ini (written by the mod on its first start) has
# it already. An existing one gets it ONCE per defaults version: the key installer_defaults (2; version 1 had switched
# AFR on) marks that it was done - from then on the player's own changes stay (the VR settings panel's Rendering
# method, or afr_rendering in gowrvr.ini).
$DefaultsVersion = 2
function Set-VrModDefaults([string]$game) {
    $ini = Join-Path $game 'gowrvr.ini'
    $what = 'Native rendering'
    if (-not (Test-Path -LiteralPath $ini)) {
        Say "VR settings: $what"
        return
    }
    try {
        $lines = [System.Collections.Generic.List[string]]([System.IO.File]::ReadAllLines($ini))
        $have = 0
        foreach ($l in $lines) {
            if ($l -match '^\s*installer_defaults\s*=\s*([0-9.]+)') { $have = [double]$Matches[1] }
        }
        if ($have -ge $DefaultsVersion) {
            Say 'VR settings: your own choices kept'
            return
        }
        $want = [ordered]@{ 'afr_rendering' = '0' }
        foreach ($k in $want.Keys) {
            $found = $false
            for ($i = 0; $i -lt $lines.Count; $i++) {
                if ($lines[$i] -match "^\s*$k\s*=") { $lines[$i] = "$k=$($want[$k])"; $found = $true }
            }
            if (-not $found) { $lines.Add("$k=$($want[$k])") }
        }
        # (one marker line: an older one and its comment replaced)
        for ($i = $lines.Count - 1; $i -ge 0; $i--) {
            if ($lines[$i] -match '^\s*installer_defaults\s*=' -or $lines[$i] -match '^# Set once by the installer') { $lines.RemoveAt($i) }
        }
        $lines.Add("# Set once by the installer ($what) - your own changes are kept.")
        $lines.Add("installer_defaults=$DefaultsVersion")
        [System.IO.File]::WriteAllLines($ini, $lines, (New-Object System.Text.UTF8Encoding $false))
        Say "VR settings: $what on (your other choices kept)"
    } catch {
        Warn "The VR settings (gowrvr.ini) could not be changed ($($_.Exception.Message))."
    }
}

# =================================================================================================================
if ($Mode -eq 'Install') {
    Banner 'GOD OF WAR RAGNAROK VR MOD  -  INSTALL'
    $payload = Join-Path $Files $DllName
    if (-not (Test-Path -LiteralPath $payload)) { Bad "files\$DllName is missing - unzip the mod again."; Done 1 }
    $game = Find-GameDir
    if (-not $game) { Bad 'No God of War Ragnarok folder found - nothing was changed.'; Done 1 }
    Say "Game folder: $game"
    if (Test-GameRunning) { Warn 'God of War Ragnarok is running. Close it, then run this again.'; Done 1 }
    Set-Content -LiteralPath $StateGame -Value $game -Encoding UTF8

    $dst = Join-Path $game $DllName
    if (Test-Path -LiteralPath $dst) {
        if (-not (Test-OurDll $dst)) {
            Bad "There is already a $DllName in the game folder that is NOT this mod"
            Say '(another mod or tool). It was left alone. Move it somewhere else if you want'
            Say 'this VR mod instead, then run this again.'
            Done 1
        }
        if ((Get-FileHash -LiteralPath $dst).Hash -eq (Get-FileHash -LiteralPath $payload).Hash) {
            Say "${DllName}: already installed and up to date"
        } else {
            Copy-Item -LiteralPath $payload -Destination $dst -Force
            Say "${DllName}: updated to this release"
        }
    } else {
        Copy-Item -LiteralPath $payload -Destination $dst
        Say "${DllName}: installed"
    }
    try { Unblock-File -LiteralPath $dst } catch { }

    Set-VrGameSettings $game
    Set-VrModDefaults $game

    Write-Host ''
    Say 'Done. From now on just start God of War Ragnarok as usual with your headset on - VR starts by itself.'
    Say 'Uninstall any time with "Uninstall VR mod.cmd" in this folder.'
    Done 0
}

if ($Mode -eq 'Uninstall') {
    Banner 'GOD OF WAR RAGNAROK VR MOD  -  UNINSTALL'
    $game = Find-GameDir
    if (-not $game) { Bad 'No God of War Ragnarok folder found - nothing was changed.'; Done 1 }
    Say "Game folder: $game"
    # (before the question: never make the player confirm and only then say the game must be closed)
    if (Test-GameRunning) { Warn 'God of War Ragnarok is running - close it first, then run this again.'; Done 1 }
    Write-Host ''
    Say 'This will move to the Recycle Bin (nothing is deleted for good):'
    Say "  - $DllName (the mod) from the game folder"
    Say '  - if you want: gowrvr.ini (your VR settings) and the gowrvr_logs folder'
    Say '  - this GOWR_VR_MOD folder'
    Say 'Your saves, GoWR.exe and every other game file are left alone.'
    Write-Host ''
    $a = Read-Host '   Type YES and press Enter to uninstall (anything else cancels)'
    if ($a -ne 'YES' -and $a -ne 'yes') { Say 'Cancelled. Nothing was changed.'; Done 0 }
    if (Test-GameRunning) { Warn 'God of War Ragnarok is running - close it first, then run this again.'; Done 1 }
    Write-Host ''

    $dll = Join-Path $game $DllName
    if (Test-Path -LiteralPath $dll) {
        if (Test-OurDll $dll) {
            if (Send-ToRecycleBin $dll $game) { Say "$DllName (the mod) -> Recycle Bin" }
        } else { Warn "$DllName in the game folder is not this mod - left alone" }
    } else { Say "${DllName}: not installed" }

    Restore-Settings $game

    $k = Read-Key 'Also move gowrvr.ini (your VR settings) and the gowrvr_logs folder to the Recycle Bin? Press Y or N:' @('Y', 'N')
    if ($k -eq 'Y') {
        foreach ($f in @('gowrvr.ini', 'gowrvr.ini.tmp', 'gowrvr_movenames.txt', 'gowrvr_logs')) {
            if (Send-ToRecycleBin (Join-Path $game $f) $game) { Say "$f -> Recycle Bin" }
        }
    } else {
        Say 'gowrvr.ini and gowrvr_logs kept'
    }

    # this folder: only when it is really the mod's own folder - inside the game folder but not the game folder,
    # with the mod's files in it and no program file anywhere inside (Send-ToRecycleBin checks the last two again)
    $modOk = (Test-Path -LiteralPath (Join-Path $ModDir 'tools\gowrvr_setup.ps1')) -and
             (Test-Path -LiteralPath (Join-Path $ModDir 'Uninstall VR mod.cmd')) -and
             -not (Test-Path -LiteralPath (Join-Path $ModDir 'GoWR.exe'))
    Write-Host ''
    if ($modOk -and (Send-ToRecycleBin $ModDir $game)) {
        Say "$ModDir -> Recycle Bin"
    } else {
        Say "This folder was left where it is: $ModDir"
        Say 'Delete it yourself if you do not need it any more.'
    }
    Write-Host ''
    Say 'Done. God of War Ragnarok starts normally on your monitor again.'
    Done 0
}

# ---- a copy of the player's saves for a bug report (GoW 2018 v0.3.0, owner 2026-11-15) ---------------------------
# Where God of War Ragnarok keeps its saves on PC: <Saved Games>\God of War Ragnar<o-umlaut>k\<a folder per account (the
# store's account ID)>\GOWRSAVE0 .. GOWRSAVE9 (the slots) beside userpreferences (seen on the developer's PC 2026-11-17).
# "Saved Games" is read from Windows' own setting (User Shell Folders) because it can be moved (OneDrive, another
# drive); %USERPROFILE%\Saved Games otherwise.
# SAFETY - the saves are never changed: refused while the game runs (no half-written save copied); each file is opened
# for READING only (FileShare.ReadWrite: never locked against the game); its SHA-256 is taken before and after and the
# copy's must match; nothing is written, moved, renamed or deleted under Saved Games. The copy goes to a new folder in
# %TEMP%, is zipped onto the Desktop, and only that temporary copy is removed. Folders named backup* (the player's own
# backups) are skipped; each account folder is named profile_1, profile_2 ... in the zip (no account ID in it).
function Get-SavedGamesDir {
    try {
        $v = (Get-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders' `
              -ErrorAction Stop).'{4C5C32FF-BB9D-43b0-B5B4-2D72E54EAAA4}'
        if ($v) {
            $p = [Environment]::ExpandEnvironmentVariables($v)
            if (Test-Path -LiteralPath $p) { return $p }
        }
    } catch { }
    return (Join-Path $env:USERPROFILE 'Saved Games')
}

function Get-Sha256([string]$path) {
    $s = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try {
        $h = [Security.Cryptography.SHA256]::Create()
        return [BitConverter]::ToString($h.ComputeHash($s))
    } finally { $s.Dispose() }
}

if ($Mode -eq 'Save') {
    Banner 'GOD OF WAR RAGNAROK VR MOD  -  COPY MY SAVE'
    if (Test-GameRunning) { Warn 'God of War Ragnarok is running. Close it first (a save is copied only while the game is closed), then run this again.'; Done 1 }
    # (the folder name has an o-umlaut: built from its code point - this script is kept ASCII only)
    $root = Join-Path (Get-SavedGamesDir) ('God of War Ragnar' + [char]0x00F6 + 'k')
    if (-not (Test-Path -LiteralPath $root)) { Bad "No God of War Ragnarok saves were found (looked in $root)."; Done 1 }
    $accounts = @(Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notmatch '^(?i)backup' -and @(Get-ChildItem -LiteralPath $_.FullName -File -Filter 'GOWRSAVE*' -ErrorAction SilentlyContinue).Count -gt 0 })
    if ($accounts.Count -eq 0) { Bad "No GOWRSAVE file was found in $root."; Done 1 }
    Say "Your saves: $root"
    Say 'They are only READ - nothing in that folder is changed, moved or deleted.'
    $stamp = Get-Date -Format 'yyyy-MM-dd_HHmmss'
    $tmp = Join-Path $env:TEMP "gowrvr_save_copy_$stamp"
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    $zip = $null
    $copied = 0
    try {
        $i = 0
        foreach ($acc in $accounts) {
            $i++
            $dst = Join-Path $tmp "profile_$i"
            New-Item -ItemType Directory -Force -Path $dst | Out-Null
            # only the saves themselves (GOWRSAVE0 .. GOWRSAVE9) - nothing else from the folder
            foreach ($f in Get-ChildItem -LiteralPath $acc.FullName -File -Filter 'GOWRSAVE*' -ErrorAction SilentlyContinue) {
                $before = Get-Sha256 $f.FullName
                $to = Join-Path $dst $f.Name
                $in = [IO.File]::Open($f.FullName, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
                try {
                    $out = [IO.File]::Open($to, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
                    try { $in.CopyTo($out) } finally { $out.Dispose() }
                } finally { $in.Dispose() }
                if ((Get-Sha256 $to) -ne $before) { Bad "The copy of $($f.Name) did not match the original - nothing was sent."; Done 1 }
                if ((Get-Sha256 $f.FullName) -ne $before) { Warn "$($f.Name) changed while it was copied (is the game starting?) - run this again with the game closed."; Done 1 }
                $copied++
            }
        }
        $desk = [Environment]::GetFolderPath('Desktop')
        if (-not $desk -or -not (Test-Path -LiteralPath $desk)) { $desk = $env:USERPROFILE }
        $zip = Join-Path $desk "GoWR_VR_save_$stamp.zip"
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::CreateFromDirectory($tmp, $zip, [IO.Compression.CompressionLevel]::Optimal, $false)
    } catch {
        Bad "The save could not be copied ($($_.Exception.Message)). Your saves were not changed."
        Done 1
    } finally {
        # only this tool's own temporary copy (a new folder under %TEMP%) - never anything under Saved Games
        $t = [IO.Path]::GetFullPath($tmp)
        if ($t.StartsWith([IO.Path]::GetFullPath($env:TEMP), [StringComparison]::OrdinalIgnoreCase) -and $t -match 'gowrvr_save_copy_') {
            Remove-Item -LiteralPath $t -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    Say "Saved a copy: $zip ($copied file(s), $($accounts.Count) profile(s); your saves are unchanged)"
    Say 'Attach that zip to your bug report.'
    try { Start-Process explorer.exe "/select,`"$zip`"" } catch { }
    Done 0
}
