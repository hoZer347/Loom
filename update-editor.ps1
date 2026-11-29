<#
.SYNOPSIS
    Brings the Release editor of the copy it sits in up to master, and tells
    the editors left open to take it.

.DESCRIPTION
    The editor is rebuilt when master moved there after the build. A running
    editor is moved aside rather than blocking the link, the way its own full
    refresh does. One run at a time; a second waits, then checks again.

    Each editor open from this copy is then told over MCP what to do: update,
    which stops its run, saves what is unsaved and restarts it on the new build
    once no game or page is building and no test is queued, or update-scripts,
    which stops its run and compiles over unsaved work. Either takes back any
    question about saving that is on screen. An editor on -Project
    is told whatever -ScriptsOnly says, and any other only when the build is
    newer than it. Demos and hidden runs are left alone.

    An extension links against the editor's exports, so one installed with a
    manifest naming this copy is rebuilt once the editor, or a commit of its
    source folder's git repository (when it is one), is newer than it, by
    the update-extension.ps1 in its source folder, before any editor restarts
    onto the new build. A manifest may carry Library, the file that script
    builds, which is then judged instead of <name>.dll in the extensions folder.

    Exits non-zero if a build fails or an open editor cannot be reached. An
    extension that fails to build leaves open editors on the build they have.

.PARAMETER Project
    The project the merge landed on, when it was not the engine's.

.PARAMETER ScriptsOnly
    With -Project, the merge changed only that project's scripts.

.PARAMETER BuildOnly
    Rebuilds and tells nobody.

.PARAMETER Port
    The MCP port the editors share.

.PARAMETER Extensions
    The folder extensions are installed in.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File 'C:\Users\3hoze\Desktop\Loom\update-editor.ps1' -Project 'C:\Users\3hoze\Desktop\RTS' -ScriptsOnly
#>
[CmdletBinding()]
param(
    [string] $Project,
    [switch] $ScriptsOnly,
    [switch] $BuildOnly,
    [int] $Port = 1780,
    [string] $Extensions = (Join-Path $env:LOCALAPPDATA 'Loom\Extensions')
)

$ErrorActionPreference = 'Stop'

$Configuration = 'Release'
$Output = Join-Path $PSScriptRoot "x64\$Configuration"
$Editor = Join-Path $Output 'Loom Editor.exe'
$Locked = @($Editor, (Join-Path $Output 'Loom Editor.pdb'))
$AsideExtension = '.aside'
$ManifestExtension = '.extension.json'
$AutomatedFlags = '--play', '--screenshot', '--ui-script'
$McpTimeoutSeconds = 15

#region Editor build

function Update-EditorBuild
{
    # Left by earlier runs; the ones a running editor still holds stay until it closes.
    Get-ChildItem $Output -Filter "*$AsideExtension" -ErrorAction SilentlyContinue |
        ForEach-Object { try { Remove-Item -LiteralPath $_.FullName } catch { } }

    # When master moved here; a branch merged later carries older commit dates.
    $moved = & git -C $PSScriptRoot reflog -1 --format=%gd --date=unix master
    if ($LASTEXITCODE -ne 0 -or $moved -notmatch '\{(\d+)\}') { throw "Could not read when master last moved in $PSScriptRoot." }

    $updated = [DateTimeOffset]::FromUnixTimeSeconds([long]$Matches[1]).UtcDateTime
    $built = if (Test-Path $Editor) { (Get-Item $Editor).LastWriteTimeUtc } else { [DateTime]::MinValue }

    if ($updated -le $built)
    {
        Write-Output "$Editor is up to date."
        return
    }

    $msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease `
        -find 'MSBuild\**\Bin\amd64\MSBuild.exe' | Select-Object -First 1
    if (-not $msbuild) { throw 'No MSBuild found.' }

    # A running exe can be renamed but not written. The copy put back keeps
    # its timestamps, so the link sees it as the old build and replaces it.
    $asides = @{}

    foreach ($file in $Locked | Where-Object { Test-Path $_ })
    {
        $asides[$file] = "$file.$([DateTime]::UtcNow.Ticks)$AsideExtension"
        Move-Item -LiteralPath $file -Destination $asides[$file]
        Copy-Item -LiteralPath $asides[$file] -Destination $file
    }

    Write-Output "Building $Editor"
    & $msbuild (Join-Path $PSScriptRoot 'Loom.sln') '-t:Loom Editor' "-p:Configuration=$Configuration" -p:Platform=x64 -nologo -v:m '-clp:ErrorsOnly;WarningsOnly;Summary' -m -nr:false
    $result = $LASTEXITCODE

    # A failed link can leave nothing behind; the last good build goes back.
    foreach ($file in $asides.Keys | Where-Object { -not (Test-Path $_) })
    {
        Copy-Item -LiteralPath $asides[$file] -Destination $file
    }

    if ($result -ne 0) { throw "$Editor failed to build." }
}

#endregion

#region Extensions

function Update-Extensions
{
    $built = (Get-Item $Editor).LastWriteTimeUtc

    foreach ($manifest in Get-ChildItem $Extensions -Filter "*$ManifestExtension" -ErrorAction SilentlyContinue)
    {
        $extension = Get-Content -LiteralPath $manifest.FullName -Raw | ConvertFrom-Json
        if ([IO.Path]::GetFullPath($extension.LoomRoot) -ne [IO.Path]::GetFullPath($PSScriptRoot)) { continue }

        $name = $manifest.Name.Substring(0, $manifest.Name.Length - $ManifestExtension.Length)
        $libraryPath = if ($extension.Library) { $extension.Library } else { Join-Path $Extensions "$name.dll" }
        $library = Get-Item -LiteralPath $libraryPath -ErrorAction SilentlyContinue
        if ($library -and $library.LastWriteTimeUtc -ge $built)
        {
            $committed = [DateTime]::MinValue
            if ($extension.Source -and (Test-Path -LiteralPath $extension.Source))
            {
                # A native command's stderr would otherwise raise under Stop when the source is no repository.
                $previous = $ErrorActionPreference
                $ErrorActionPreference = 'Continue'
                $output = @(& git -C $extension.Source log -1 --format=%ct 2>$null)
                $exit = $LASTEXITCODE
                $ErrorActionPreference = $previous
                $seconds = if ($output.Count -gt 0) { [string]$output[0] } else { "" }
                if ($exit -eq 0 -and $seconds -match '^\d+$') { $committed = [DateTimeOffset]::FromUnixTimeSeconds([long]$seconds).UtcDateTime }
            }

            if ($library.LastWriteTimeUtc -ge $committed) { continue }
        }

        Write-Output "Rebuilding the extension $name"
        $script = Join-Path $extension.Source 'update-extension.ps1'
        $arguments = @('-LoomRoot', $PSScriptRoot)
        if ((Get-Command -Name $script).Parameters.ContainsKey('Extensions')) { $arguments += @('-Extensions', $Extensions) }
        & powershell -NoProfile -ExecutionPolicy Bypass -File $script @arguments
        if ($LASTEXITCODE -ne 0) { throw "The extension $name failed to build against $Editor, so open editors stay on the build they have." }
    }
}

#endregion

#region Build lock

function Update-Build
{
    $mutex = [Threading.Mutex]::new($false, 'Global\LoomUpdateEditor')
    # A run killed while holding it leaves it abandoned, and this one owns it anyway.
    try { [void]$mutex.WaitOne() } catch [Threading.AbandonedMutexException] { }

    try
    {
        Update-EditorBuild
        Update-Extensions
    }
    finally
    {
        $mutex.ReleaseMutex()
    }
}

#endregion

#region Open editors

# The tool's text, or a throw naming what it answered instead.
function Invoke-EditorTool([string] $Tool, [hashtable] $Arguments = @{})
{
    $body = @{ jsonrpc = '2.0'; id = 1; method = 'tools/call'; params = @{ name = $Tool; arguments = $Arguments } } | ConvertTo-Json -Depth 4
    $reply = Invoke-RestMethod -Uri "http://127.0.0.1:$Port/mcp" -Method Post -ContentType 'application/json' `
        -Headers @{ Accept = 'application/json' } -Body $body -TimeoutSec $McpTimeoutSeconds

    if ($reply.error -or $reply.result.isError) { throw "The editor refused $Tool`: $($reply | ConvertTo-Json -Depth 6 -Compress)" }

    $reply.result.content[0].text
}

function Get-OpenEditors
{
    Get-CimInstance Win32_Process -Filter "Name = 'Loom Editor.exe'" | Where-Object {
        $line = $_.CommandLine
        $_.ExecutablePath -eq $Editor -and
            -not ($AutomatedFlags | Where-Object { $line -like "*$_*" })
    }
}

function Send-Updates
{
    $open = @(Get-OpenEditors)

    if (-not $open)
    {
        Write-Output 'No editor is open. The next one opened builds what it needs.'
        return
    }

    $built = (Get-Item $Editor).LastWriteTimeUtc
    $listing = Invoke-EditorTool 'editors'

    foreach ($process in $open)
    {
        $block = [regex]::Match($listing, "Editor (\d+)\r?\nProcess: $($process.ProcessId)\r?\nProject: ([^\r\n]*)")
        if (-not $block.Success) { throw "Editor $($process.ProcessId) is older than the update commands, so it needs one restart by hand." }

        $id = $block.Groups[1].Value
        $onProject = $Project -and ([IO.Path]::GetFullPath($block.Groups[2].Value) -eq [IO.Path]::GetFullPath($Project))
        $stale = $process.CreationDate.ToUniversalTime() -lt $built

        $command = if ($stale -or ($onProject -and -not $ScriptsOnly)) { 'update' } elseif ($onProject) { 'update-scripts' }
        if (-not $command) { continue }

        Invoke-EditorTool 'command' @{ command = $command; editor = $id } | Out-Null
        Write-Output "Editor $($process.ProcessId) told to $command."
    }
}

#endregion

Update-Build

if (-not $BuildOnly) { Send-Updates }
