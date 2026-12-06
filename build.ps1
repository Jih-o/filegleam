param(
    [string]$VisualStudio,
    [switch]$Checks,
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'dist'),
    [string]$AppIcon
)

$ErrorActionPreference = 'Stop'

if (-not $VisualStudio) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $VisualStudio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
}
if (-not $VisualStudio) {
    throw 'Install Visual Studio Build Tools with Desktop development with C++, or pass -VisualStudio.'
}

$setup = Join-Path $VisualStudio 'Common7\Tools\VsDevCmd.bat'
$compilerEnvironment = & $env:ComSpec /d /c "call `"$setup`" -no_logo -arch=x64 -host_arch=x64 && set"
if ($LASTEXITCODE -ne 0) { throw 'Could not initialize the MSVC x64 toolchain.' }
foreach ($line in $compilerEnvironment) {
    if ($line -match '^(PATH|INCLUDE|LIB|LIBPATH)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}

$source = Join-Path $PSScriptRoot 'src'
$intermediate = Join-Path $PSScriptRoot 'build'
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
New-Item -ItemType Directory -Path $intermediate, $output -Force | Out-Null

$commonOptions = @('/nologo', '/std:c++20', '/EHsc', '/O2', '/guard:cf', '/MT', '/W4', '/WX', '/utf-8', '/permissive-',
    '/DUNICODE', '/D_UNICODE', '/DWIN32_LEAN_AND_MEAN', '/DNOMINMAX', '/D_WIN32_WINNT=0x0A00')
$engineSources = @('search.cpp', 'everything.cpp', 'local_index.cpp', 'quick_actions.cpp', 'exchange_rates.cpp') |
    ForEach-Object { Join-Path $source $_ }
$panelSources = @('search_worker.cpp', 'hotkey.cpp', 'shell_actions.cpp', 'shell_icons.cpp', 'panel_renderer.cpp', 'numeric_motion.cpp', 'glass_window.cpp', 'window_shadow.cpp', 'panel.cpp') | ForEach-Object { Join-Path $source $_ }
$engineLibraries = @('user32.lib', 'shell32.lib', 'shlwapi.lib', 'ole32.lib', 'uuid.lib', 'winhttp.lib', 'xmllite.lib')
$panelLibraries = @('gdi32.lib', 'oleaut32.lib', 'advapi32.lib', 'dwmapi.lib', 'comctl32.lib', 'd2d1.lib', 'dwrite.lib', 'windowscodecs.lib', 'd3d11.lib', 'dxguid.lib', 'windowsapp.lib', 'CoreMessaging.lib')
$resource = Join-Path $intermediate 'app.res'
$resourceOptions = @('/nologo', '/fo', $resource)
if ($AppIcon) {
    $icon = Get-Item -LiteralPath $AppIcon
    if ($icon.PSIsContainer -or $icon.Extension -ine '.ico') {
        throw '-AppIcon requires a Windows .ico file.'
    }
    $stagedIcon = Join-Path $intermediate 'custom-app.ico'
    if ($icon.FullName -ine $stagedIcon) {
        Copy-Item -LiteralPath $icon.FullName -Destination $stagedIcon -Force
    }
    $resourceOptions += @('/d', 'FILEGLEAM_CUSTOM_ICON')
}

Push-Location $source
try {
    & rc.exe @resourceOptions app.rc
    if ($LASTEXITCODE -ne 0) { throw 'Resource compilation failed.' }
} finally {
    Pop-Location
}

Push-Location $intermediate
try {
    & cl.exe @commonOptions /c @engineSources @panelSources
    if ($LASTEXITCODE -ne 0) { throw 'C++ compilation failed.' }
    $engineObjects = @('search.obj', 'everything.obj', 'local_index.obj', 'quick_actions.obj', 'exchange_rates.obj')
    $panelObjects = @('search_worker.obj', 'hotkey.obj', 'shell_actions.obj', 'shell_icons.obj', 'panel_renderer.obj', 'numeric_motion.obj', 'glass_window.obj', 'window_shadow.obj', 'panel.obj')
    $program = Join-Path $output 'FileGleam.exe'
    & link.exe /nologo /subsystem:windows /manifest:no /guard:cf /opt:ref /opt:icf "/out:$program" @engineObjects @panelObjects $resource @engineLibraries @panelLibraries
    if ($LASTEXITCODE -ne 0) { throw 'Linking FileGleam failed.' }
    if ($Checks) {
        $iconSource = Join-Path $PSScriptRoot 'checks\app_icon.cpp'
        $iconProgram = Join-Path $intermediate 'FileGleamIconCheck.exe'
        & cl.exe @commonOptions "/I$source" "/Fe:$iconProgram" $iconSource /link user32.lib shell32.lib gdi32.lib ole32.lib
        if ($LASTEXITCODE -ne 0) { throw 'Building the application icon check failed.' }
        $benchSource = Join-Path $PSScriptRoot 'checks\benchmark.cpp'
        $benchProgram = Join-Path $intermediate 'FileGleamCheck.exe'
        & cl.exe @commonOptions "/I$source" "/Fe:$benchProgram" $benchSource @engineObjects /link @engineLibraries
        if ($LASTEXITCODE -ne 0) { throw 'Linking the benchmark failed.' }
        $pathSource = Join-Path $PSScriptRoot 'checks\path_search.cpp'
        $pathProgram = Join-Path $intermediate 'FileGleamPathCheck.exe'
        & cl.exe @commonOptions "/I$source" "/Fe:$pathProgram" $pathSource @engineObjects /link @engineLibraries
        if ($LASTEXITCODE -ne 0) { throw 'Building the path checks failed.' }
        $renderSource = Join-Path $PSScriptRoot 'checks\rendering.cpp'
        $renderProgram = Join-Path $intermediate 'FileGleamRenderCheck.exe'
        & cl.exe @commonOptions "/I$source" "/Fe:$renderProgram" $renderSource panel_renderer.obj window_shadow.obj numeric_motion.obj quick_actions.obj search.obj /link gdi32.lib user32.lib ole32.lib dwmapi.lib d2d1.lib dwrite.lib windowscodecs.lib
        if ($LASTEXITCODE -ne 0) { throw 'Building the rendering checks failed.' }
        $shadowSource = Join-Path $PSScriptRoot 'checks\window_shadow.cpp'
        $shadowProgram = Join-Path $intermediate 'FileGleamShadowCheck.exe'
        & cl.exe @commonOptions "/I$source" "/Fe:$shadowProgram" "/Fo:shadow_check.obj" $shadowSource panel_renderer.obj window_shadow.obj /link gdi32.lib user32.lib ole32.lib dwmapi.lib d2d1.lib dwrite.lib windowscodecs.lib
        if ($LASTEXITCODE -ne 0) { throw 'Building the desktop shadow checks failed.' }
        $dragSource = Join-Path $PSScriptRoot 'checks\file_drag.cpp'
        $dragProgram = Join-Path $intermediate 'FileGleamDragCheck.exe'
        & cl.exe @commonOptions "/I$source" "/Fe:$dragProgram" $dragSource shell_actions.obj search.obj /link @engineLibraries oleaut32.lib advapi32.lib gdi32.lib
        if ($LASTEXITCODE -ne 0) { throw 'Building the file drag checks failed.' }
    }
    Write-Output $program
} finally {
    Pop-Location
}
