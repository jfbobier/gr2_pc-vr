# Starts Gravity Rush 2 in VR using gr2vr.json (next to this script). Everything is relative to this folder, so the
# drive letter does not matter. Saves and caches stay in .\user. -DryRun prints what would happen and starts nothing.
param([switch]$DryRun)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$cfg = Get-Content (Join-Path $root 'gr2vr.json') -Raw -Encoding UTF8 | ConvertFrom-Json
function Get-Setting($name, $default) {
    $p = $cfg.PSObject.Properties[$name]
    if ($p -and $null -ne $p.Value) { return $p.Value } else { return $default }
}
function Set-Env($name, $value) {
    if ($null -ne $value -and "$value" -ne '') { Set-Item "Env:$name" ([string]$value) } else { Remove-Item "Env:$name" -ErrorAction SilentlyContinue }
}
$inv = [Globalization.CultureInfo]::InvariantCulture

# mods: 60 FPS and the resolution tier
$modsSrc = Join-Path $root 'gr2vr\mods'
$modsDst = Join-Path $root 'user\mods'
$tier = [string](Get-Setting 'resolution' '2160')
if ($tier -notin '1080', '1440', '2160') { throw 'gr2vr.json: "resolution" must be 1080, 1440 or 2160' }
if (-not $DryRun) {
    New-Item -ItemType Directory -Force $modsDst | Out-Null
    foreach ($f in 'GR2_60FPS_illusion.xml', 'GR2_RES_1440p.xml', 'GR2_RES_4K.xml') { Remove-Item (Join-Path $modsDst $f) -ErrorAction SilentlyContinue }
    if (Get-Setting 'fps60' $true) { Copy-Item (Join-Path $modsSrc 'GR2_60FPS_illusion.xml') $modsDst }
    if ($tier -eq '1440') { Copy-Item (Join-Path $modsSrc 'GR2_RES_1440p.xml') $modsDst }
    if ($tier -eq '2160') { Copy-Item (Join-Path $modsSrc 'GR2_RES_4K.xml') $modsDst }
}
$outputRes = @{ '1080' = $null; '1440' = '2560x1440'; '2160' = '3840x2160' }[$tier]

# environment for the VR layer
Set-Env GR2_VR 1
Set-Env GR2_OUTPUT_RES $outputRes
$eye = Get-Setting 'eye_height' $null
if ($null -eq $eye -and $tier -eq '1440') { $eye = 1440 }
Set-Env GR2_VR_EYE_HEIGHT $eye
if ((Get-Setting 'stereo' 'native') -eq 'native') { Set-Env GR2_VR_STEREO mv } else { Set-Env GR2_VR_STEREO $null }
Set-Env GR2_VR_IPD (Get-Setting 'ipd_meters' $null)
Set-Env GR2_VR_SCALE ([double](Get-Setting 'world_scale' 1.0)).ToString($inv)
Set-Env GR2_VR_FOLLOW_GAIN ([double](Get-Setting 'follow_speed' 1.0)).ToString($inv)
Set-Env GR2_VR_ZOOM (Get-Setting 'zoom' 'auto')
Set-Env GR2_VR_ZOOM_FILL ([double](Get-Setting 'zoom_fill' 0.9)).ToString($inv)
$fov = Get-Setting 'fov_scale' 1.3
if ("$fov" -eq 'auto') { Set-Env GR2_VR_FOV 'auto' } else { Set-Env GR2_VR_FOV ([double]$fov).ToString($inv) }
if (Get-Setting 'fov_lock' $true) { Set-Env GR2_VR_FOV_LOCK '1' } else { Set-Env GR2_VR_FOV_LOCK '0' }
$lev = Get-Setting 'fov_scale_levitate' 'auto'
if ("$lev" -eq 'auto' -or "$lev" -eq 'same') { Set-Env GR2_VR_FOV_LEVITATE "$lev" } else { Set-Env GR2_VR_FOV_LEVITATE ([double]$lev).ToString($inv) }
if (Get-Setting 'follow_kat_up' $true) { Set-Env GR2_VR_KAT_UP '1' } else { Set-Env GR2_VR_KAT_UP '0' }
$camMode = [string](Get-Setting 'camera_mode' 'head')
if ($camMode -notin 'head', 'stick') { throw 'gr2vr.json: "camera_mode" must be "head" or "stick"' }
Set-Env GR2_VR_CAMERA $camMode
Set-Env GR2_VR_HEAD_PIVOT ([double](Get-Setting 'head_pivot' 1.0)).ToString($inv)
Set-Env GR2_VR_HEAD_PIVOT_PITCH ([double](Get-Setting 'head_pivot_pitch' 1.0)).ToString($inv)
Set-Env GR2_VR_HEAD_MIN_ELEV ([double](Get-Setting 'head_min_elevation' -5)).ToString($inv)
if (Get-Setting 'head_position' $true) { Set-Env GR2_VR_HEAD_POS '1' } else { Set-Env GR2_VR_HEAD_POS '0' }
if (Get-Setting 'head_level' $false) { Set-Env GR2_VR_HEAD_LEVEL '1' } else { Set-Env GR2_VR_HEAD_LEVEL '0' }
$hud = [string](Get-Setting 'hud' 'world')
if ($hud -notin 'world', 'screen') { throw 'gr2vr.json: "hud" must be "world" or "screen"' }
Set-Env GR2_VR_HUD $hud
Set-Env GR2_VR_HUD_SCALE ([double](Get-Setting 'hud_scale' 1.0)).ToString($inv)
# log: basic by default (start-up, warnings, freezes, crashes); debug_log true adds the periodic telemetry and statistics
if (Get-Setting 'debug_log' $false) { Set-Env GR2_VR_LOG '1'; Set-Env TLG_FRAME_STATS '1' } else { Set-Env GR2_VR_LOG '0'; Set-Env TLG_FRAME_STATS '0' }
$saveDir = Get-Setting 'save_dir' $null
if ($saveDir) {
    if (-not [IO.Path]::IsPathRooted($saveDir)) { $saveDir = Join-Path $root $saveDir }
    Set-Env GR2_SAVE_DIR $saveDir
} else { Set-Env GR2_SAVE_DIR $null }
if (Get-Setting 'motion_blur' $false) { Set-Env GR2_VR_MOTION_BLUR '1' } else { Set-Env GR2_VR_MOTION_BLUR '0' }
$uiScale = Get-Setting 'ui_scale' 'auto'
if ("$uiScale" -eq 'auto') { Set-Env GR2_VR_UI_SCALE 'auto' } else { Set-Env GR2_VR_UI_SCALE ([double]$uiScale).ToString($inv) }
Set-Env GR2_VR_UI_MARGIN ([double](Get-Setting 'ui_margin' 0.92)).ToString($inv)
Set-Env GR2_VR_UI_VS (Get-Setting 'ui_vertex_shaders' '7ff3ec61,239eaa3a,591e6b63,13c2ea85')
Set-Env TLG_CAPTURE_TRIGGER (Join-Path $root 'capture.trigger')
Set-Env TLG_CAPTURE_DIR (Join-Path $root 'captures')
Set-Env XR_RUNTIME_JSON (Get-Setting 'openxr_runtime_json' $null)
foreach ($old in 'GR2_VR_AER', 'GR2_VR_FOLLOW', 'GR2_VR_STICK', 'GR2_NEO') { Remove-Item "Env:$old" -ErrorAction SilentlyContinue }

# launcher settings (merged; backup kept once): game folder found relative to this folder, system_lib here, windowed, vsync off
$settingsPath = Join-Path $env:APPDATA 'gr2-launcher\settings.json'
$gameDir = $null
if (Test-Path $settingsPath) {
    $s = Get-Content $settingsPath -Raw -Encoding UTF8 | ConvertFrom-Json
} else {
    $s = [pscustomobject]@{ game_language = 'en'; ui_language = 'auto'; native_audio = $true; stick_deadzone = 10; close_on_play = $true; reopen_launcher = $true; vram_budget_mb = 12000 }
}
$parent = Split-Path $root -Parent
$cands = @((Get-Setting 'game_dir' $null), (Join-Path $parent 'Gravity.Rush.2\Game'), (Join-Path $parent 'Gravity.Rush.2-VR\Game'), $s.game_dir) | Where-Object { $_ }
$gameDir = $cands | Where-Object { Test-Path (Join-Path $_ 'eboot.bin') } | Select-Object -First 1
if (-not $gameDir) { throw "Game folder not found (no eboot.bin in: $($cands -join '; ')). Set ""game_dir"" in gr2vr.json." }
$settings = @{ game_dir = ($gameDir -replace '\\', '/'); system_lib_dir = (Join-Path $root 'system_lib'); display_mode = 'Windowed'; vsync = $false; gs_outline_off = $true }
foreach ($k in $settings.Keys) { if ($s.PSObject.Properties[$k]) { $s.$k = $settings[$k] } else { $s | Add-Member -NotePropertyName $k -NotePropertyValue $settings[$k] } }
if (-not $DryRun) {
    New-Item -ItemType Directory -Force (Split-Path $settingsPath) | Out-Null
    if ((Test-Path $settingsPath) -and -not (Test-Path "$settingsPath.before-vr")) { Copy-Item $settingsPath "$settingsPath.before-vr" }
    # plain UTF-8 WITHOUT a byte-order mark (the port's launcher cannot read a BOM)
    [IO.File]::WriteAllText($settingsPath, ($s | ConvertTo-Json -Depth 5), (New-Object Text.UTF8Encoding $false))
}

Write-Host "Gravity Rush 2 VR: $tier, 60 FPS $(Get-Setting 'fps60' $true), stereo $(Get-Setting 'stereo' 'native'), UI scale $(Get-Setting 'ui_scale' 'auto'), FOV $(Get-Setting 'fov_scale' 1.3) (lock $(Get-Setting 'fov_lock' $true), levitation $(Get-Setting 'fov_scale_levitate' 'auto')), follow Kat's up $(Get-Setting 'follow_kat_up' $true)"
Write-Host "Game:  $gameDir"
Write-Host "Saves: $(Join-Path $root 'user')"
if ($DryRun) { Get-ChildItem Env: | Where-Object { $_.Name -like 'GR2_*' -or $_.Name -like 'XR_*' } | ForEach-Object { Write-Host ("  {0}={1}" -f $_.Name, $_.Value) }; return }
Write-Host "Start your headset's OpenXR runtime first (SteamVR / Meta Link / Virtual Desktop) and connect a gamepad."
Start-Process -FilePath (Join-Path $root 'Play Gravity Rush 2.exe') -WorkingDirectory $root
