param(
    [string]$Dependencies = $(if ($env:CHATGPT_DEPENDENCE) { $env:CHATGPT_DEPENDENCE } else { 'D:/ChatGPT/dependence' }),
    [string]$ArenaSource = $(if ($env:FIGHTLAB_SOKU_ARENA_SOURCE) { $env:FIGHTLAB_SOKU_ARENA_SOURCE } else { 'D:/ChatGPT/soku_replay_lab' }),
    [switch]$ReleaseModule,
    [switch]$Competitive,
    [switch]$FastTransport,
    [switch]$Projectiles,
    [switch]$DenseProjectiles,
    [switch]$Combat,
    [switch]$Fusion,
    [switch]$GodAI,
    [switch]$TrimStartupRender,
    [switch]$GameOnly,
    [switch]$DirectStart,
    [switch]$CpuResources,
    [switch]$OfflineImports,
    [switch]$PackedStock,
    [switch]$MappedArchives,
    [switch]$MemoryJournal,
    [switch]$StartupAudit,
    [string]$OutputDir,
    [switch]$EventRewards
)
$ErrorActionPreference = 'Stop'
if ($FastTransport -and (!$Competitive -or $ReleaseModule)) {
    throw 'FastTransport requires the competitive training bridge.'
}
if ($Projectiles -and !$FastTransport) { throw 'Projectile sampling requires the competitive fast bridge.' }
if ($DenseProjectiles -and !$Projectiles) { throw 'Dense observation requires projectile sampling.' }
if ($Combat -and (!$FastTransport -or $Projectiles)) { throw 'Combat sampling requires a separate competitive fast bridge.' }
if ($Fusion -and (!$Competitive -or (!$ReleaseModule -and !$FastTransport) -or $Projectiles -or $Combat)) {
    throw 'Fusion requires a dedicated competitive fast bridge or a competitive release module.'
}
if ($TrimStartupRender -and (!$FastTransport -or !$OutputDir)) {
    throw 'The startup render variant requires FastTransport and an explicit OutputDir.'
}
if ($GameOnly -and (!$TrimStartupRender -or $Projectiles)) {
    throw 'The game-only bridge requires the basic startup render variant.'
}
if ($DirectStart -and !$GameOnly) { throw 'Direct startup requires the game-only bridge.' }
if (($CpuResources -or $StartupAudit) -and !$GameOnly) { throw 'CPU resources and startup audit require the game-only bridge.' }
if ($OfflineImports -and !$CpuResources) { throw 'Offline imports require CPU resources.' }
if ($PackedStock -and !$OfflineImports) { throw 'Packed stock requires the offline bootstrap.' }
if ($MappedArchives -and !$PackedStock) { throw 'Mapped archives require the packed stock bootstrap.' }
if ($MemoryJournal -and !$OfflineImports) { throw 'Memory journaling requires the offline standalone bridge.' }
if ($EventRewards -and (!$Fusion -or !$FastTransport -or $ReleaseModule)) {
    throw 'Event rewards require the private fusion training bridge.'
}
$out = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../../workspace/soku-live/native'))
if ($ReleaseModule) { $out = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../../workspace/soku-live/release-native')) }
if ($Competitive) {
    $subdir = if ($ReleaseModule) { 'release-native' } else { 'native' }
    $out = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "../../../workspace/competitive-v3/$subdir"))
}
if ($EventRewards) {
    $out = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../../workspace/competitive-native/reward-bridge'))
}
if ($OutputDir) { $out = [IO.Path]::GetFullPath($OutputDir) }
$build = Join-Path $out 'build'
[IO.Directory]::CreateDirectory($build) | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars32.bat'
$lines = & cmd.exe /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE) { throw 'The MSVC x86 environment is unavailable.' }
foreach ($line in $lines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2]) }
}
$sdk = Join-Path $Dependencies 'sources/soku/SokuAI-b7803b0/SokuLib'
$sdkLib = Join-Path $Dependencies 'builds/sokuai-b7803b0-win32/SokuLib/Release/SokuLib.lib'
$hooks = Join-Path $Dependencies 'sources/minhook-1.3.4/include'
$hooksLib = Join-Path $Dependencies 'builds/minhook-1.3.4-msvc-x86-release/libMinHook.x86.lib'
$render = Join-Path $ArenaSource 'modules/PracticeAi'
$scene = Join-Path $ArenaSource 'native/hooks'
Push-Location $build
try {
    if ($ReleaseModule) {
        $policy = Join-Path $PSScriptRoot '../soku_gru_release'
        $actorFlags = @()
        $playerLink = @()
        $checker = "$policy/check.cpp"
        $dllName = 'FightLabGRU.dll'
        if ($Competitive) {
            $actorFlags += '/DFIGHTLAB_COMPETITIVE_ACTOR','/DFIGHTLAB_COMPETITIVE_TIMING','/DFIGHTLAB_PROJECTILE_BRIDGE','/DFIGHTLAB_DENSE_PROJECTILES','/DFIGHTLAB_COMBAT_BRIDGE'
            if ($Fusion) {
                $framework = [IO.Path]::GetFullPath("$PSScriptRoot/../../../framework")
                $strategyBuild = Join-Path $build 'strategy-x86'
                & cmake -S $framework -B $strategyBuild -G Ninja -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
                if ($LASTEXITCODE) { throw 'Could not configure the x86 strategy library.' }
                # Localized MSVC output can leave Ninja's header dependencies empty.
                # Rebuild the release library before linking it to the player module.
                & cmake --build $strategyBuild --clean-first --target fightlab_strategy
                if ($LASTEXITCODE) { throw 'Could not build the x86 strategy library.' }
                $actorFlags += '/DFIGHTLAB_FUSION_BRIDGE','/DFIGHTLAB_PLAYER_COGNITION',"/I$framework"
                $playerLink += (Join-Path $strategyBuild 'fightlab_strategy.lib'),'ole32.lib'
            }
            $checker = Join-Path $PSScriptRoot '../soku_competitive/check.cpp'
            $dllName = 'FightLabCompetitive.dll'
        }
        & cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /utf-8 /LD @actorFlags "/I$sdk/src" "/I$sdk/directx" "/I$hooks" "/I$scene" "$policy/module.cpp" $sdkLib $hooksLib @playerLink bcrypt.lib user32.lib /link /Brepro "/OUT:$out/$dllName"
        if ($LASTEXITCODE) { throw 'Failed to build the local P2 controller.' }
        & cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /utf-8 "$checker" bcrypt.lib /link /Brepro "/OUT:$out/check.exe"
        if ($LASTEXITCODE) { throw 'Failed to build the native parity checker.' }
        & cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /utf-8 /LD /DFIGHTLAB_PRIVATE_GRU_CHECK @actorFlags "/I$policy" "/I$sdk/src" "/I$sdk/directx" "/I$hooks" "/I$scene" "/I$render" "$PSScriptRoot/module.cpp" $sdkLib $hooksLib user32.lib ws2_32.lib /link /Brepro "/OUT:$out/ReleaseProbe.dll"
        if ($LASTEXITCODE) { throw 'Failed to build the private in-game validation host.' }
        Copy-Item -LiteralPath "$sdk/LICENSE" -Destination "$out/SokuLib-LICENSE.txt"
        Copy-Item -LiteralPath (Join-Path $Dependencies 'sources/minhook-1.3.4/LICENSE.txt') -Destination "$out/MinHook-LICENSE.txt"
        if ($Fusion) { Copy-Item -LiteralPath "$PSScriptRoot/sure_v4/LICENSE" -Destination "$out/SokuSure-LICENSE.txt" }
        & dumpbin /exports "$out/$dllName"
        if ($LASTEXITCODE) { throw 'Could not read the P2 controller exports.' }
        return
    }
    $flags = @()
    if ($Competitive) { $flags += '/DFIGHTLAB_COMPETITIVE_TIMING' }
    if ($TrimStartupRender) { $flags += '/DFIGHTLAB_TRIM_STARTUP_RENDER' }
    $bridge = 'SokuLive.dll'
    if ($FastTransport) {
        $flags += '/DFIGHTLAB_FAST_FRAME_IPC'
        $bridge = 'SokuTrainingFast.dll'
    }
    if ($Projectiles) {
        $flags += '/DFIGHTLAB_PROJECTILE_BRIDGE'
        $bridge = 'SokuProjectile.dll'
    }
    if ($DenseProjectiles) {
        $flags += '/DFIGHTLAB_DENSE_PROJECTILES'
        $bridge = 'SokuDenseProjectile.dll'
    }
    if ($Combat) {
        $flags += '/DFIGHTLAB_COMBAT_BRIDGE'
        $bridge = 'SokuCombat.dll'
    }
    if ($Fusion) {
        $flags += '/DFIGHTLAB_FUSION_BRIDGE','/DFIGHTLAB_COMBAT_BRIDGE','/DFIGHTLAB_PROJECTILE_BRIDGE','/DFIGHTLAB_DENSE_PROJECTILES'
        $bridge = 'SokuFusion.dll'
    }
    $networkLib = @('ws2_32.lib')
    if ($GodAI) {
        if (!$Fusion -or !$FastTransport -or $GameOnly -or $ReleaseModule) { throw 'God AI requires the private VS fusion bridge' }
        $lua=Join-Path $Dependencies 'sources/lua-5.1.5/src'
        $sources=@(Get-ChildItem -LiteralPath $lua -Filter '*.c' | Where-Object BaseName -notin @('lua','luac','print','liolib','loslib','loadlib','linit') | ForEach-Object FullName)
        if(!$sources.Count){throw 'Missing Lua 5.1.5 in the dependencies directory'}
        Copy-Item -LiteralPath (Join-Path $lua '../COPYRIGHT') -Destination "$out/Lua-LICENSE.txt"
        & cl /nologo /c /O2 /MT /W0 @sources
        if($LASTEXITCODE){throw 'Lua 5.1 compilation failed'}
        $networkLib+=@($sources|ForEach-Object {Join-Path $build ([IO.Path]::GetFileNameWithoutExtension($_)+'.obj')})
        $flags+='/DFIGHTLAB_GOD_SCRIPT',"/I$lua"
        $bridge='SokuGod.dll'
    }
    if ($GameOnly) {
        $flags += '/DFIGHTLAB_GAME_ONLY'
        $bridge = 'FightLabGameBridge.dll'
        $networkLib = @()
    }
    if ($DirectStart) { $flags += '/DFIGHTLAB_DIRECT_START' }
    if ($CpuResources) { $flags += '/DFIGHTLAB_CPU_RESOURCES' }
    if ($OfflineImports) { $flags += '/DFIGHTLAB_OFFLINE_IMPORTS' }
    if ($MemoryJournal) { $flags += '/DFIGHTLAB_MEMORY_JOURNAL' }
    if ($StartupAudit) { $flags += '/DFIGHTLAB_STARTUP_AUDIT' }
    if ($EventRewards) { $flags += '/DFIGHTLAB_REWARD_EVENTS' }
    & cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /utf-8 /LD @flags "/I$sdk/src" "/I$sdk/directx" "/I$hooks" "/I$scene" "/I$render" "$PSScriptRoot/module.cpp" $sdkLib $hooksLib user32.lib @networkLib /link /Brepro "/OUT:$out/$bridge"
    if ($LASTEXITCODE) { throw 'Failed to build the 1.10a local match module.' }
    if ($CpuResources) {
        $source = Join-Path $PSScriptRoot '../runtime/game'
        $bootstrapSources = @("$source/desktop_free_bootstrap.cpp", "$source/cpu_resource_contract.cpp", "$source/vector_exports.cpp")
        $bootstrapFlags = @()
        if ($Fusion) { $bootstrapFlags += '/DFIGHTLAB_FUSION_BRIDGE' }
        if ($OfflineImports) {
            $bootstrapSources += "$source/offline_imports.cpp"
            $bootstrapFlags += '/DFIGHTLAB_OFFLINE_IMPORTS'
        }
        if ($PackedStock) { $bootstrapFlags += '/DFIGHTLAB_PACKED_STOCK_BOOTSTRAP' }
        if ($MappedArchives) { $bootstrapSources += "$source/archive_io.cpp" }
        & cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /utf-8 /arch:SSE2 /LD "/I$sdk/directx" @bootstrapFlags @bootstrapSources /link /Brepro "/OUT:$out/TrainingBootstrap.dll"
        if ($LASTEXITCODE) { throw 'Failed to build the CPU resource bootstrap.' }
    }
    & dumpbin /exports "$out/$bridge"
    if ($LASTEXITCODE) { throw 'Could not read the module exports.' }
} finally { Pop-Location }
