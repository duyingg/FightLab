param(
    [string]$Dependencies = $(if ($env:CHATGPT_DEPENDENCE) { $env:CHATGPT_DEPENDENCE } else { 'D:/ChatGPT/dependence' }),
    [string]$PackedImage,
    [switch]$HostOnly,
    [switch]$ReplayExporter,
    [switch]$CheckFrames,
    [switch]$EventRewards,
    [switch]$TacticalRewards,
    [switch]$PerceptionBuild,
    [string]$BuildRoot
)
$ErrorActionPreference='Stop'
$adapter=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$root=[IO.Path]::GetFullPath((Join-Path $adapter '../..'))
$runtimeBuild=Join-Path $root 'workspace/hisoutensoku/runtime/game-build'
if (!$PackedImage) { $PackedImage=Join-Path $runtimeBuild 'mapped-runtime/th123-training.exe' }
if (!$BuildRoot) { $BuildRoot=$runtimeBuild }
$BuildRoot=[IO.Path]::GetFullPath($BuildRoot)
$versionName=if($ReplayExporter){'replay-export-v7'}else{'fusion-v7'}
if ($TacticalRewards) { $EventRewards=$true; $versionName += '-tactical' }
elseif ($EventRewards) { $versionName += '-rewards' }
if ($PerceptionBuild) { $versionName="perception/$versionName" }
$version=Join-Path $BuildRoot $versionName
$bridge=Join-Path $version 'bridge'
if (!$HostOnly) {
    # Keep the x86 compiler environment in its own process before configuring x64.
    $switches = @()
    if ($EventRewards) { $switches += '-EventRewards' }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$adapter/soku_live/build.ps1" -Competitive -FastTransport -Fusion -TrimStartupRender -GameOnly -DirectStart -CpuResources -OfflineImports -PackedStock -MappedArchives -MemoryJournal -OutputDir $bridge -Dependencies $Dependencies @switches
    if ($LASTEXITCODE) { throw 'Failed to compile the x86 fusion bridge.' }
    if ($EventRewards -and !$ReplayExporter) {
        $bridgeName=if($TacticalRewards){'tactical-bridge'}else{'reward-bridge'}
        $directBridge=Join-Path $root "workspace/competitive-native/$bridgeName"
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$adapter/soku_live/build.ps1" -Competitive -FastTransport -Fusion -EventRewards -OutputDir $directBridge -Dependencies $Dependencies
        if ($LASTEXITCODE) { throw 'Failed to compile the x86 battle reward bridge for self-play.' }
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$adapter/soku_live/build.ps1" -Competitive -FastTransport -Fusion -EventRewards -GodAI -OutputDir $directBridge -Dependencies $Dependencies
        if ($LASTEXITCODE) { throw 'Failed to compile the x86 battle reward bridge for God AI.' }
    }
}
$vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars=Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$lines=& cmd.exe /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE) { throw 'The MSVC x64 environment is unavailable.' }
foreach ($line in $lines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1],$matches[2]) }
}
$ninja=Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe'
$env:VSLANG=1033
$hostBuild=Join-Path $version 'ninja'
$arguments=@('-G','Ninja',"-DCMAKE_MAKE_PROGRAM=$ninja",'-DCMAKE_BUILD_TYPE=Release',
    '-DDIRECT_START=ON','-DTRIM_STARTUP_UI=ON','-DCPU_RESOURCES=ON','-DOFFLINE_IMPORTS=ON',
    '-DMEMORY_JOURNAL=ON','-DMATCH_DIAGNOSTICS=OFF','-DFUSION_FEATURES=ON',
    $(if ($EventRewards) {'-DEVENT_REWARDS=ON'} else {'-DEVENT_REWARDS=OFF'}),
    "-DSTOCK_BRIDGE=$bridge/FightLabGameBridge.dll","-DSTOCK_BOOTSTRAP=$bridge/TrainingBootstrap.dll",
    "-DSTOCK_PACKED_IMAGE=$([IO.Path]::GetFullPath($PackedImage))",
    "-DFIGHTLAB_DEPENDENCIES=$Dependencies")
& cmake -S $PSScriptRoot -B $hostBuild @arguments
if ($LASTEXITCODE) { throw 'Failed to configure the fusion worker.' }
& cmake --build $hostBuild --config Release --parallel 4 --target FightLabGame
if ($LASTEXITCODE) { throw 'Failed to compile the fusion worker.' }
$destination=Join-Path $version 'FightLabGame.exe'
if (!(Test-Path -LiteralPath $destination) -or (Get-FileHash -LiteralPath $destination).Hash -ne (Get-FileHash -LiteralPath "$hostBuild/FightLabGame.exe").Hash) {
    Copy-Item -LiteralPath "$hostBuild/FightLabGame.exe" -Destination $destination -Force
}
if ($CheckFrames) {
    & cmake --build $hostBuild --config Release --parallel 4 --target FightLabFrameCheck
    if ($LASTEXITCODE) { throw 'Failed to compile the scripted mailbox check.' }
    & "$hostBuild/FightLabFrameCheck.exe"
    if ($LASTEXITCODE) { throw 'Scripted mailbox checks failed.' }
}
