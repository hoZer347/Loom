<#
.SYNOPSIS
    Checks which file update-editor.ps1 judges an extension's staleness on,
    and that a source committed after its library was built is rebuilt.

.DESCRIPTION
    Runs only update-editor.ps1's Update-Extensions, against scratch folders and
    a stand-in update-extension.ps1 that leaves a mark when it runs. A manifest
    with no Library is judged on <name>.dll in the extensions folder. One with a
    Library is judged on that file, whatever the extensions folder holds.
    Throws naming what failed.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File 'C:\Users\3hoze\Desktop\Loom 1\Loom Tests\update-editor-library.ps1'
#>
$ErrorActionPreference = 'Stop'

$Root = Split-Path $PSScriptRoot
$Script = Join-Path $Root 'update-editor.ps1'
$Scratch = Join-Path ([IO.Path]::GetTempPath()) "loom-update-library-test-$PID"
$ManifestExtension = '.extension.json'
$Mark = 'rebuilt.txt'
$MinutesApart = 5

$ast = [Management.Automation.Language.Parser]::ParseFile($Script, [ref]$null, [ref]$null)
$function = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Update-Extensions' }, $true)
if (-not $function) { throw 'update-editor.ps1 has no Update-Extensions.' }
$LoomRoot = $PSScriptRoot
Invoke-Expression $function.Extent.Text.Replace('$PSScriptRoot', '$LoomRoot')

function New-Case([string] $Name, [bool] $InFolder, [bool] $InLibrary, [string] $Library)
{
    $source = Join-Path $Scratch "$Name Source"
    New-Item -ItemType Directory -Force -Path $source | Out-Null
    Set-Content -LiteralPath (Join-Path $source 'update-extension.ps1') -Value "Set-Content -LiteralPath '$(Join-Path $source $Mark)' -Value 'yes'"

    $manifest = @{ Source = $source; LoomRoot = $LoomRoot }
    if ($Library) { $manifest.Library = $Library }
    $manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Extensions "$Name$ManifestExtension")

    $old = $Editor.LastWriteTimeUtc.AddMinutes(-$MinutesApart)
    $new = $Editor.LastWriteTimeUtc.AddMinutes($MinutesApart)

    foreach ($file in @(@($InFolder, (Join-Path $Extensions "$Name.dll")), @($InLibrary, $Library)))
    {
        if (-not $file[1]) { continue }
        Set-Content -LiteralPath $file[1] -Value 'x'
        (Get-Item -LiteralPath $file[1]).LastWriteTimeUtc = if ($file[0]) { $new } else { $old }
    }

    Join-Path $source $Mark
}

# Makes the case's source a repository whose one commit is that many minutes after the editor was built.
function Set-Commit([string] $Mark, [int] $Minutes)
{
    $source = Split-Path $Mark
    $date = $Editor.LastWriteTimeUtc.AddMinutes($Minutes).ToString('yyyy-MM-ddTHH:mm:ssZ')
    $env:GIT_COMMITTER_DATE = $date
    $env:GIT_AUTHOR_DATE = $date

    try
    {
        & git -C $source init -q
        if ($LASTEXITCODE -ne 0) { throw "git init failed in $source." }
        & git -C $source add -A
        if ($LASTEXITCODE -ne 0) { throw "git add failed in $source." }
        & git -C $source -c user.name=Test -c user.email=test@example.invalid commit -q -m only
        if ($LASTEXITCODE -ne 0) { throw "git commit failed in $source." }
    }
    finally
    {
        Remove-Item Env:GIT_COMMITTER_DATE, Env:GIT_AUTHOR_DATE
    }
}

try
{
    $Extensions = Join-Path $Scratch 'Extensions'
    New-Item -ItemType Directory -Force -Path $Extensions | Out-Null
    $built = Join-Path $Scratch 'Built'
    New-Item -ItemType Directory -Force -Path $built | Out-Null

    $editorFile = Join-Path $Scratch 'Loom Editor.exe'
    Set-Content -LiteralPath $editorFile -Value 'x'
    $Editor = Get-Item -LiteralPath $editorFile

    $plainStale = New-Case 'Plain Stale' $false $false ''
    $plainFresh = New-Case 'Plain Fresh' $true $false ''
    $libraryStale = New-Case 'Library Stale' $true $false (Join-Path $built 'Library Stale.dll')
    $libraryFresh = New-Case 'Library Fresh' $false $true (Join-Path $built 'Library Fresh.dll')
    $libraryMissing = New-Case 'Library Missing' $true $false (Join-Path $built 'Nowhere.dll')
    Remove-Item -LiteralPath (Join-Path $built 'Nowhere.dll') -ErrorAction SilentlyContinue
    $committedAfter = New-Case 'Committed After' $false $true (Join-Path $built 'Committed After.dll')
    Set-Commit $committedAfter ($MinutesApart * 2)
    $committedBefore = New-Case 'Committed Before' $false $true (Join-Path $built 'Committed Before.dll')
    Set-Commit $committedBefore (-$MinutesApart)

    Update-Extensions | Out-Null

    $expected = [ordered]@{
        'no Library and no dll in the folder'     = @($plainStale, $true)
        'no Library, a current dll in the folder' = @($plainFresh, $false)
        'a stale Library, a current folder dll'   = @($libraryStale, $true)
        'a current Library, no folder dll'        = @($libraryFresh, $false)
        'a missing Library'                       = @($libraryMissing, $true)
        'a source committed after its Library'    = @($committedAfter, $true)
        'a source committed before its Library'   = @($committedBefore, $false)
    }

    foreach ($case in $expected.Keys)
    {
        $rebuilt = Test-Path -LiteralPath $expected[$case][0]
        if ($rebuilt -ne $expected[$case][1]) { throw "$case`: rebuilt was $rebuilt, expected $($expected[$case][1])." }
    }

    Write-Output 'update-editor-library passed.'
}
finally
{
    Remove-Item -LiteralPath $Scratch -Recurse -Force -ErrorAction SilentlyContinue
}
