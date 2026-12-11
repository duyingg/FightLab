$ErrorActionPreference='Stop'
$dir = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../../workspace/youmu-scratch/native'))
$work = Join-Path $dir 'build'
[IO.Directory]::CreateDirectory($work) | Out-Null
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$install = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vcvars = Join-Path $install 'VC/Auxiliary/Build/vcvars32.bat'
$lines = & cmd.exe /d /c "call `"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw 'Could not set up MSVC x86.' }
foreach ($line in $lines) {
    if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1],$matches[2]) }
}
$include='D:/ChatGPT/dependence/sources/minhook-1.3.4/include'
$library='D:/ChatGPT/dependence/builds/minhook-1.3.4-msvc-x86-release/libMinHook.x86.lib'
Push-Location $work
try {
    & cl /nologo /std:c++17 /EHsc /O2 /MT /W4 /LD "/I$include" "$PSScriptRoot/module.cpp" $library /link "/OUT:$dir/PracticeAi.dll"
    if ($LASTEXITCODE) { throw 'DLL build failed' }
    & cl /nologo /std:c++17 /EHsc /O2 /MT /W4 "$PSScriptRoot/check.cpp" /link /OUT:check.exe
    if ($LASTEXITCODE) { throw 'Check build failed' }
    & dumpbin /exports "$dir/PracticeAi.dll"
    & dumpbin /dependents "$dir/PracticeAi.dll"
} finally { Pop-Location }
