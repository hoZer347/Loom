<#
.SYNOPSIS
    Checks the Plugins panel against a running editor.

.DESCRIPTION
    Opens this slot's Release editor on a Win32 desktop of its own, with
    LOCALAPPDATA and TEMP moved to a scratch folder, and --extensions naming a
    folder apart from LOCALAPPDATA's. The extensions folder holds the fixture
    and a manifest naming a second build of it outside the folder.
    The panel must be in the Window menu and list both. Ticking Project on the
    manifest's plugin must run its install.ps1, add an extension= line to the
    .loomproject and load it; unticking must undo all three. Removing the
    fixture must delete it and free its panel. Downloading from a local git
    repository must clone it under Sources, run its update-extension.ps1 with
    the editor's extensions folder, and load what it installs there; removing
    that must delete the clone. Adding a library through Add must copy it into
    the extensions folder and load it.
    Removing a plugin in the project must run its install.ps1 -Uninstall and
    take its extension= line out. The download's install.ps1 writes a script
    component, which the editor must compile in, and compile out once it is
    taken out of the project. A download committed to after it was built,
    or behind its remote, must offer Update; Update and Update All must run its
    update-extension.ps1, fast-forward it and leave no Update behind, and a
    failing build must be reported.
    Throws naming what failed.
    A slot only: the user's Loom refuses, since its settings hold what they
    left open.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File 'C:\Users\3hoze\Desktop\Loom 1\Loom Tests\plugins-panel.ps1'
#>
$ErrorActionPreference = 'Stop'

#region Setup

$Root = Split-Path $PSScriptRoot
$Editor = Join-Path $Root 'x64\Release\Loom Editor.exe'
$Fixture = Join-Path $PSScriptRoot 'Extension Fixture\Reload Fixture.vcxproj'
$Scratch = Join-Path ([IO.Path]::GetTempPath()) "loom-plugins-panel-$PID"
$AppData = Join-Path $Scratch 'AppData'
$TempFolder = Join-Path $Scratch 'Temp'
$Extensions = Join-Path $Scratch 'Extensions'
$DefaultExtensions = Join-Path $AppData 'Loom\Extensions'
$Project = Join-Path $Scratch 'Game'
$ProjectFile = Join-Path $Project 'Game.loomproject'
$Elsewhere = Join-Path $Scratch 'Elsewhere'
$ToolSource = Join-Path $Scratch 'Tool Source'
$RepositoryName = 'Loom Neural Net'
$Repository = Join-Path $Scratch $RepositoryName
$Sources = Join-Path $Extensions "Sources\$RepositoryName"
$GlobalDll = 'Reload Fixture.dll'
$ToolName = 'Project Fixture'
$ToolDll = Join-Path $Elsewhere "$ToolName.dll"
$ToolLine = 'extension=../Elsewhere/Project Fixture.dll'
$InstallMarker = Join-Path $Project 'installed.txt'
$DownloadMarker = Join-Path $Project 'Scripts\Downloaded.hpp'
$StartSeconds = 60
$CompileSeconds = 240
$JobSeconds = 120
$PollMilliseconds = 250
$SettleSeconds = 2
$ToolSeconds = 15
$Utf8 = [Text.Encoding]::UTF8
$ReplyEncoding = [Text.Encoding]::GetEncoding('iso-8859-1')
$MainMenuBar = '##MainMenuBar'
$MenuWindow = '##Menu_00'
$OpenWindowMenu = "click `"$MainMenuBar`" `"Window`""
$CloseMenu = 'key escape'
$PluginsId = '###Plugins'
$PluginsPanel = [char]::ConvertFromUtf32(0x1F50C) + " Plugins$PluginsId"
$RemoveDialog = '###removePlugin'
$LibraryDialog = 'Add a Plugin Library##filebrowser'
$GlobalPanel = 'F Reload Fixture###Reload Fixture'
$ProjectPanel = 'F Project Fixture###Project Fixture'
$ProjectBox = '##project'
$CatalogueRow = 2
$MenuClicks = 2
$CommitGapSeconds = 2
$Committer = @('-c', 'user.name=Loom Tests', '-c', 'user.email=tests@loom.invalid')
$DownloadDll = Join-Path $Sources "Build\$RepositoryName.dll"
$CpuShare = 0.8
$BuildJobs = [Math]::Max(1, [Math]::Floor([Environment]::ProcessorCount * $CpuShare))

$common = & git -C $Root rev-parse --path-format=absolute --git-common-dir
if ([IO.Path]::GetFullPath((Split-Path $common -Parent)) -eq [IO.Path]::GetFullPath($Root)) { throw "$Root is the user's Loom. Run a slot's copy." }

. (Join-Path $Root 'MSBuild.ps1')
$msbuild = Find-MSBuild

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

public static class PluginsDesktop
{
	[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
	struct StartupInfo
	{
		public int size;
		public string reserved;
		public string desktop;
		public string title;
		public int x, y, width, height, columns, rows, fill, flags;
		public short show, reservedSize;
		public IntPtr reservedBytes, input, output, error;
	}

	[StructLayout(LayoutKind.Sequential)]
	struct ProcessInformation
	{
		public IntPtr process, thread;
		public int id, threadId;
	}

	const uint AllAccess = 0x10000000;

	[DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
	static extern IntPtr CreateDesktopW(string name, IntPtr device, IntPtr mode, int flags, uint access, IntPtr security);

	[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
	static extern bool CreateProcessW(string application, StringBuilder line, IntPtr processSecurity, IntPtr threadSecurity, bool inherit, int flags, IntPtr environment, string folder, ref StartupInfo startup, out ProcessInformation process);

	public static int Start(string name, string application, string line, string folder)
	{
		if (CreateDesktopW(name, IntPtr.Zero, IntPtr.Zero, 0, AllAccess, IntPtr.Zero) == IntPtr.Zero)
			throw new Win32Exception();

		StartupInfo startup = new StartupInfo();
		startup.size = Marshal.SizeOf(startup);
		startup.desktop = name;

		ProcessInformation process;

		if (!CreateProcessW(application, new StringBuilder(line), IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, folder, ref startup, out process))
			throw new Win32Exception();

		return process.id;
	}
}
'@

#endregion

#region Helpers

function Invoke-Build([string] $What, [string[]] $Arguments)
{
    $output = & $msbuild @Arguments -p:Configuration=Release -p:Platform=x64 -nologo -v:m "-m:$BuildJobs" -nr:false 2>&1
    if ($LASTEXITCODE -ne 0) { throw "Building $What failed:`n$($output -join "`n")" }
}

function Invoke-Git([string[]] $Arguments)
{
    $output = & git @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) { throw "git $($Arguments -join ' ') failed:`n$($output -join "`n")" }
}

function Invoke-Tool([string] $Tool, [hashtable] $Arguments = @{})
{
    $body = @{ jsonrpc = '2.0'; id = 1; method = 'tools/call'; params = @{ name = $Tool; arguments = $Arguments } } | ConvertTo-Json -Depth 4
    $reply = Invoke-RestMethod -Uri "http://127.0.0.1:$port/mcp" -Method Post -ContentType 'application/json' -Headers @{ Accept = 'application/json' } `
        -Body ($Utf8.GetBytes($body)) -TimeoutSec $ToolSeconds
    if ($reply.error -or $reply.result.isError) { throw "$Tool failed: $($reply | ConvertTo-Json -Depth 6 -Compress)" }
    $Utf8.GetString($ReplyEncoding.GetBytes($reply.result.content[0].text))
}

function Wait-For([scriptblock] $Until, [string] $What, [int] $Seconds = $JobSeconds)
{
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt $Seconds)
    {
        $done = try { & $Until } catch { $false }
        if ($done) { return }
        Start-Sleep -Milliseconds $PollMilliseconds
    }
    throw "No $What within $Seconds seconds. Console: $(Get-ConsoleText)"
}

function Get-ComponentCount
{
    if ((Invoke-Tool 'state') -match 'Scripts: Loaded (\d+) component') { [int] $Matches[1] } else { -1 }
}

function Invoke-Ui([string] $Script)
{
    Invoke-Tool 'ui' @{ script = $Script } | Out-Null
    Start-Sleep -Seconds $SettleSeconds
}

function Get-Items { (Invoke-Tool 'ui_items') -split "`r?`n" | Where-Object { $_ } | ForEach-Object { , ($_ -split "`t") } }

function Test-Item([string] $Label) { @(Get-Items | Where-Object { ($_[1] -eq $Label) -or (($_[1] -split '##')[0] -eq $Label) }).Count -gt 0 }

function Test-Listed([string] $Panel)
{
    Invoke-Ui $OpenWindowMenu
    $found = Test-Item $Panel
    Invoke-Ui $CloseMenu
    $found
}

function Test-PluginsInFront { @(Get-Items | Where-Object { $_[0] -like "*$PluginsId*" -and $_[1] -eq 'Installed' }).Count -gt 0 }

# A panel behind another tab is still shown, so its menu item hides it first and the second click brings it to the front.
function Open-Plugins
{
    $clicks = 0
    while (-not (Test-PluginsInFront) -and $clicks -lt $MenuClicks)
    {
        Invoke-Ui "$OpenWindowMenu`nclick `"$MenuWindow`" `"$PluginsPanel`""
        $clicks++
    }
    if (-not (Test-PluginsInFront)) { throw 'The Window menu did not bring the Plugins panel to the front.' }
}

# Hides the panel for a frame and shows it again, so it scans and checks for updates.
function Reopen-Plugins
{
    if (Test-PluginsInFront) { Invoke-Ui "$OpenWindowMenu`nclick `"$MenuWindow`" `"$PluginsPanel`"" }
    Open-Plugins
}

function Get-DownloadWritten { (Get-Item -LiteralPath $DownloadDll).LastWriteTimeUtc }

# The panel's items with this label, top to bottom: one a row for a row's checkbox or button.
function Get-Rows([string] $Label)
{
    ,@(Get-Items | Where-Object { $_[0] -like "*$PluginsId*" -and $_[1] -eq $Label } | Sort-Object { [double] $_[3] })
}

function Click-Row([string] $Label, [int] $Row)
{
    $rows = Get-Rows $Label
    if ($rows.Count -le $Row) { throw "The Plugins panel has $($rows.Count) $Label items, not $($Row + 1). Console: $(Get-ConsoleText)" }
    $f = $rows[$Row]
    Invoke-Ui ("click {0} {1}" -f ([double] $f[2] + [double] $f[4] / 2), ([double] $f[3] + [double] $f[5] / 2))
}

function Get-ConsoleText { try { (Invoke-Tool 'console') -join "`n" } catch { '' } }

function Assert-That([bool] $Condition, [string] $Message)
{
    if (-not $Condition) { throw "$Message Console: $(Get-ConsoleText)" }
}

function Get-ProjectText { [IO.File]::ReadAllText($ProjectFile) }

function Stop-Started
{
    $started = @(Get-CimInstance Win32_Process -Filter "Name = 'Loom Editor.exe'" | Where-Object { $_.ExecutablePath -eq $Editor -and $_.CommandLine -like "*--mcp $port*" })
    foreach ($process in $started) { Stop-Process -Id $process.ProcessId -Force -ErrorAction SilentlyContinue }
    foreach ($process in $started) { Wait-Process -Id $process.ProcessId -Timeout $ToolSeconds -ErrorAction SilentlyContinue }
}

function New-Fixtures
{
    $build = Join-Path $Scratch 'Fixture'
    Invoke-Build 'the fixture' @($Fixture, "-p:OutDir=$build\Global\", "-p:IntDir=$build\Global\Intermediate\", '-p:ProjectVariant=false')
    Invoke-Build 'the project fixture' @($Fixture, "-p:OutDir=$build\Project\", "-p:IntDir=$build\Project\Intermediate\", '-p:ProjectVariant=true')
    $global = Join-Path $build "Global\$GlobalDll"

    Copy-Item -LiteralPath $global -Destination $Extensions
    Copy-Item -LiteralPath $global -Destination $Project
    Copy-Item -LiteralPath (Join-Path $build "Project\$GlobalDll") -Destination $ToolDll

    Set-Content -LiteralPath (Join-Path $ToolSource 'install.ps1') -Encoding ascii -Value @(
        'param([string] $Project, [switch] $Uninstall)',
        '$marker = Join-Path $Project ''installed.txt''',
        'if ($Uninstall) { Remove-Item -LiteralPath $marker } else { Set-Content -LiteralPath $marker -Value ''yes'' }')

    $manifest = @{ Source = $ToolSource; LoomRoot = $Root; Library = $ToolDll } | ConvertTo-Json
    Set-Content -LiteralPath (Join-Path $Extensions "$ToolName.extension.json") -Value $manifest -Encoding ascii

    Set-Content -LiteralPath (Join-Path $Repository 'update-extension.ps1') -Encoding ascii -Value @(
        'param([Parameter(Mandatory)] [string] $LoomRoot, [string] $Extensions = (Join-Path $env:LOCALAPPDATA ''Loom\Extensions''))',
        '$ErrorActionPreference = ''Stop''',
        'New-Item -ItemType Directory -Force $extensions | Out-Null',
        "`$library = Join-Path `$PSScriptRoot 'Build\$RepositoryName.dll'",
        'New-Item -ItemType Directory -Force (Split-Path $library) | Out-Null',
        "Copy-Item -LiteralPath '$global' -Destination `$library -Force",
        '(Get-Item -LiteralPath $library).LastWriteTimeUtc = [DateTime]::UtcNow',
        "@{ Source = `$PSScriptRoot; LoomRoot = `$LoomRoot; Library = `$library } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path `$extensions '$RepositoryName.extension.json') -Encoding ascii")

    Set-Content -LiteralPath (Join-Path $Repository 'install.ps1') -Encoding ascii -Value @(
        'param([string] $Project, [switch] $Uninstall)',
        '$marker = Join-Path $Project ''Scripts\Downloaded.hpp''',
        'if ($Uninstall) { Remove-Item -LiteralPath $marker } else { New-Item -ItemType Directory -Force (Split-Path $marker) | Out-Null; Set-Content -LiteralPath $marker -Value ''#pragma once'', ''#include "Loom.h"'', ''struct Downloaded final : Loom::Component<Downloaded> { };'' }')

    Invoke-Git @('-C', $Repository, 'init', '--quiet')
    Invoke-Git @('-C', $Repository, 'add', '.')
    Invoke-Git @('-C', $Repository, '-c', 'user.name=Loom Tests', '-c', 'user.email=tests@loom.invalid', 'commit', '--quiet', '-m', 'Fixture')

    Set-Content -LiteralPath $ProjectFile -Value 'name=Game' -Encoding ascii
}

#endregion

#region Run

$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start()
$port = $listener.LocalEndpoint.Port
$listener.Stop()

New-Item -ItemType Directory $Extensions, $TempFolder, $Project, $Elsewhere, $ToolSource, $Repository | Out-Null

try
{
    Invoke-Build 'the Release editor' @((Join-Path $Root 'Loom.sln'), '-t:Loom Editor')
    New-Fixtures

    $env:LOCALAPPDATA = $AppData
    $env:TEMP = $TempFolder
    $env:TMP = $TempFolder

    [PluginsDesktop]::Start("Loom plugins panel $port", $Editor, "`"$Editor`" --extensions `"$Extensions`" --mcp $port `"$ProjectFile`"", $Project) | Out-Null
    Wait-For { (Invoke-Tool 'state') -match 'Project: ' } 'editor answering' $StartSeconds
    Wait-For { (Get-ComponentCount) -ge 0 } 'scripts compiled' $CompileSeconds
    $components = Get-ComponentCount

    Assert-That (Test-Listed $PluginsPanel) 'The Window menu has no Plugins panel.'
    Open-Plugins

    Wait-For { (Get-Rows 'Remove').Count -eq 2 } 'row for each of the two plugins'
    Assert-That (Test-Listed $GlobalPanel) 'The extensions folder''s fixture did not load.'
    Assert-That (-not (Test-Listed $ProjectPanel)) 'The manifest''s plugin loaded before it was put in the project.'

    # Sorted by name: Project Fixture, then Reload Fixture.
    Click-Row $ProjectBox 0
    Wait-For { (Get-ProjectText) -match [regex]::Escape($ToolLine) } 'extension= line in the project'
    Wait-For { Test-Listed $ProjectPanel } 'project plugin loaded'
    Assert-That (Test-Path -LiteralPath $InstallMarker) 'Ticking Project did not run the plugin''s install.ps1.'

    Open-Plugins
    Click-Row $ProjectBox 0
    Wait-For { (Get-ProjectText) -notmatch 'extension=' } 'extension= line taken out of the project'
    Wait-For { -not (Test-Listed $ProjectPanel) } 'project plugin freed'
    Assert-That (-not (Test-Path -LiteralPath $InstallMarker)) 'Unticking Project did not run the plugin''s install.ps1 -Uninstall.'
    Assert-That ((Get-ProjectText) -match 'name=Game') 'Unticking Project took more than its line out of the project.'

    Open-Plugins
    Click-Row 'Remove' 1
    Invoke-Ui "click `"$RemoveDialog`" `"Remove`""
    Wait-For { -not (Test-Path -LiteralPath (Join-Path $Extensions $GlobalDll)) } 'fixture deleted'
    Wait-For { -not (Test-Listed $GlobalPanel) } 'removed fixture freed'

    Open-Plugins
    Invoke-Ui "click `"$PluginsId`" `"Browse`""
    Invoke-Ui "click `"$PluginsId`" `"##repository`"`ntype file:///$($Repository -replace '\\', '/')"
    Invoke-Ui "click `"$PluginsId`" `"Download##repository`""
    Wait-For { Test-Path -LiteralPath (Join-Path $Sources 'update-extension.ps1') } 'clone under Sources'
    Wait-For { Test-Listed $GlobalPanel } 'downloaded plugin loaded'
    Assert-That (-not (Test-Path -LiteralPath $DefaultExtensions)) 'The download''s build wrote to the default extensions folder, not the editor''s.'
    Wait-For { Test-Path -LiteralPath $DownloadMarker } 'download installed into the open project'
    Assert-That ((Get-ProjectText) -match 'extension=') 'The download is not in the open project.'
    Wait-For { (Get-ComponentCount) -eq $components + 1 } 'compile of the script the download installed' $CompileSeconds

    Open-Plugins
    Invoke-Ui "click `"$PluginsId`" `"Installed`""
    Wait-For { (Get-Rows 'Remove').Count -eq 2 } 'row for the download'
    $downloadTop = [double] (Get-Rows 'Remove')[0][3]
    $box = (Get-Rows $ProjectBox | Sort-Object { [Math]::Abs([double] $_[3] - $downloadTop) })[0]
    Invoke-Ui ("click {0} {1}" -f ([double] $box[2] + [double] $box[4] / 2), ([double] $box[3] + [double] $box[5] / 2))
    Wait-For { -not (Test-Path -LiteralPath $DownloadMarker) } 'download taken out of the project'
    Wait-For { (Get-ComponentCount) -eq $components } 'compile without the script taken out' $CompileSeconds

    Open-Plugins
    Invoke-Ui "click `"$PluginsId`" `"Browse`""
    Click-Row 'Download' $CatalogueRow
    Wait-For { Test-Path -LiteralPath $DownloadMarker } 'download put into a project without it'
    Wait-For { (Get-ComponentCount) -eq $components + 1 } 'compile of the script put back' $CompileSeconds
    Assert-That ((Get-ProjectText) -match 'extension=') 'Downloading again did not put the plugin in the project.'

    Reopen-Plugins
    Invoke-Ui "click `"$PluginsId`" `"Installed`""
    Wait-For { (Get-Rows 'Remove').Count -eq 2 } 'row for the download'
    Assert-That ((Get-Rows 'Update').Count -eq 0) 'A plugin built after its last commit offered an update.'

    Start-Sleep -Seconds $CommitGapSeconds
    Invoke-Git (@('-C', $Repository) + $Committer + @('commit', '--allow-empty', '--quiet', '-m', 'Pulled change'))
    Invoke-Git @('-C', $Sources, 'pull', '--ff-only', '--quiet')
    Reopen-Plugins
    Wait-For { (Get-Rows 'Update').Count -eq 1 } 'Update offered for a source committed after its library was built'
    $written = Get-DownloadWritten
    Click-Row 'Update' 0
    Wait-For { (Get-DownloadWritten) -gt $written } 'update-extension.ps1 run by the row''s Update'
    Wait-For { (Get-Rows 'Update').Count -eq 0 } 'Update gone once the plugin rebuilt'
    Wait-For { Test-Listed $GlobalPanel } 'updated plugin loaded'

    Invoke-Git (@('-C', $Repository) + $Committer + @('commit', '--allow-empty', '--quiet', '-m', 'Upstream change'))
    Reopen-Plugins
    Wait-For { (Get-Rows 'Update').Count -eq 1 } 'Update offered for a download behind its remote'
    $written = Get-DownloadWritten
    Invoke-Ui "click `"$PluginsId`" `"Update All`""
    Wait-For { (Get-DownloadWritten) -gt $written } 'update-extension.ps1 run by Update All'
    Wait-For { (& git -C $Sources rev-parse HEAD) -eq (& git -C $Repository rev-parse HEAD) } 'download fast-forwarded to its remote'
    Wait-For { (Get-Rows 'Update').Count -eq 0 } 'Update gone once the download caught up'
    Assert-That ((Get-ConsoleText) -notmatch 'Plugins: ') 'An update that worked reported a failure.'

    Set-Content -LiteralPath (Join-Path $Repository 'update-extension.ps1') -Encoding ascii -Value @(
        'param([Parameter(Mandatory)] [string] $LoomRoot, [string] $Extensions)',
        'throw "broken fixture build"')
    Invoke-Git @('-C', $Repository, 'add', '.')
    Invoke-Git (@('-C', $Repository) + $Committer + @('commit', '--quiet', '-m', 'Broken build'))
    Reopen-Plugins
    Wait-For { (Get-Rows 'Update').Count -eq 1 } 'Update offered for the broken upstream'
    Click-Row 'Update' 0
    Wait-For { (Get-ConsoleText) -match "Plugins: Updating $RepositoryName failed" } 'failed update reported'
    Assert-That (Test-Listed $GlobalPanel) 'A failed update unloaded the plugin.'

    Open-Plugins
    Invoke-Ui "click `"$PluginsId`" `"Installed`""
    Wait-For { (Get-Rows 'Remove').Count -eq 2 } 'row for the download'
    Click-Row 'Remove' 0
    Invoke-Ui "click `"$RemoveDialog`" `"Remove`""
    Wait-For { -not (Test-Path -LiteralPath $Sources) } 'clone deleted'
    Wait-For { -not (Test-Listed $GlobalPanel) } 'removed download freed'
    Assert-That (-not (Test-Path -LiteralPath (Join-Path $Extensions "$RepositoryName.extension.json"))) 'Removing the download left its manifest.'
    Assert-That (-not (Test-Path -LiteralPath $DownloadMarker)) 'Removing the download did not run its install.ps1 -Uninstall.'
    Assert-That ((Get-ProjectText) -notmatch 'extension=') 'Removing the download left its extension= line.'

    Open-Plugins
    Invoke-Ui "click `"$PluginsId`" `"Add`"`nclick `"`" `"Library...`""
    Invoke-Ui "click `"$LibraryDialog`" `"[F] $GlobalDll`""
    Invoke-Ui "click `"$LibraryDialog`" `" ok `""
    Wait-For { Test-Path -LiteralPath (Join-Path $Extensions $GlobalDll) } 'library copied into the extensions folder'
    Wait-For { Test-Listed $GlobalPanel } 'added library loaded'

    Open-Plugins
    Click-Row $ProjectBox 0
    Wait-For { Test-Path -LiteralPath $InstallMarker } 'project plugin installed again'
    Wait-For { Test-Listed $ProjectPanel } 'project plugin loaded again'
    Open-Plugins
    Click-Row 'Remove' 0
    Invoke-Ui "click `"$RemoveDialog`" `"Remove`""
    Wait-For { -not (Test-Path -LiteralPath (Join-Path $Extensions "$ToolName.extension.json")) } 'project plugin''s manifest deleted'
    Wait-For { -not (Test-Listed $ProjectPanel) } 'removed project plugin freed'
    Assert-That ((Get-ProjectText) -notmatch 'extension=') 'Removing a project plugin left its extension= line.'
    Assert-That (-not (Test-Path -LiteralPath $InstallMarker)) 'Removing a project plugin did not run its install.ps1 -Uninstall.'

    Assert-That ((Get-ConsoleText) -notmatch "Plugins: (?!Updating $RepositoryName failed)") 'The panel reported a failure.'

    Write-Output 'plugins-panel passed.'
}
finally
{
    Stop-Started
    Remove-Item -LiteralPath $Scratch -Recurse -Force -ErrorAction SilentlyContinue
}

#endregion
