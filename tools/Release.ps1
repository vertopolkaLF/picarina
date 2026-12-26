param([switch]$TestOnly, [switch]$RequireRepo)
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
$config = Get-Content src/release.blood -Raw
if ($config -cnotmatch 'APP_VERSION: str = "((?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2})"') { throw 'Invalid version' }
$version = $Matches[1]
if ($config -cnotmatch 'RELEASE_REPO: str = "((?:[A-Za-z0-9-]+/[A-Za-z0-9_.-]+)?)"') { throw 'Invalid repository' }
$repo = $Matches[1]
if (!$repo) {
    if ($RequireRepo) { throw 'Set RELEASE_REPO before publishing' }
    Write-Warning 'Offline build. No GitHub repository configured.'
}
$dist = [IO.Directory]::CreateDirectory("$PWD\dist").FullName
$work = [IO.Directory]::CreateDirectory("$dist\package-$([Guid]::NewGuid().ToString('N'))").FullName
$payload = "$work\payload"
[void][IO.Directory]::CreateDirectory("$payload\assets\fonts")
$csc = "$env:windir\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
$refs = @('/r:System.IO.Compression.dll','/r:System.Web.Extensions.dll')
"internal static class Build { public const string Repo = `"$repo`"; public const string Version = `"$version`"; }" | Set-Content "$work\Build.cs" -Encoding ascii
& $csc /nologo /platform:x64 /optimize+ @refs "/out:$payload\Picarina.Update.exe" release\Updater.cs "$work\Build.cs"
if ($LASTEXITCODE) { throw 'Updater compilation failed' }
& $csc /nologo /platform:x64 @refs /main:UpdaterTests "/out:$work\Tests.exe" release\Updater.cs release\UpdaterTests.cs "$work\Build.cs"
if ($LASTEXITCODE) { throw 'Test compilation failed' }
if ($TestOnly) {
    & "$PSScriptRoot\Codecs.ps1" -Destination $payload -Test
    & "$PSScriptRoot\Studio.ps1" -Destination $payload -Test
    blood build codeccheck.main --release -o "$payload\CodecCheck.exe"
    if ($LASTEXITCODE) { throw 'Codec integration build failed' }
    $batch = [IO.Directory]::CreateDirectory("$work\batch").FullName
    $second = "$([char]0x424)$([char]0x43e)$([char]0x442)$([char]0x43e) 2"
    Copy-Item assets/app-32.png "$batch\a.png"
    Copy-Item assets/app-64.png "$batch\$second.png"
    [IO.File]::WriteAllText("$batch\bad.png", "invalid")
    [IO.File]::WriteAllText("$batch\a.tiff", "keep")
    # PowerShell does not always wait for a Windows GUI executable.
    $check = Start-Process -FilePath "$payload\CodecCheck.exe" -ArgumentList "--batch-check `"$batch`"" -WindowStyle Hidden -PassThru -Wait
    if ($check.ExitCode) { throw "Codec integration failed ($($check.ExitCode))" }
    if ([IO.File]::ReadAllText("$batch\a.tiff") -ne 'keep' -or !(Test-Path "$batch\a-converted.tiff") -or
        !(Test-Path "$batch\$second.tiff") -or (Test-Path "$batch\bad.tiff")) { throw 'Batch output mismatch' }
    # Use the same locked UI ABI as Build.ps1, even with multiple cached versions.
    $uiLock = [regex]::Match([IO.File]::ReadAllText("$PWD\package.lock"), 'name: "ui"[^}]*hash: "blake3:([a-f0-9]{64})"')
    if (!$uiLock.Success) { throw 'Missing locked UI package' }
    $uiHeaders = "$PWD\.blood\pkgs\$($uiLock.Groups[1].Value)\win"
    gcc -Wall -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -I "$uiHeaders" -O3 -static release/SoftwareTests.c -o "$work\SoftwareTests.exe" -luser32 -lgdi32
    if ($LASTEXITCODE) { throw 'Software renderer test compilation failed' }
    & "$work\SoftwareTests.exe"
    if ($LASTEXITCODE) { throw "Software renderer tests failed ($LASTEXITCODE)" }
    gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -O2 -static release/SessionTests.c -o "$work\SessionTests.exe" -luser32 -lshell32 -ladvapi32 -lgdi32 -lole32 -loleaut32 -ldwmapi -luuid -lcomdlg32 -lcomctl32 -lcrypt32 -lwindowscodecs
    if ($LASTEXITCODE) { throw 'Session test compilation failed' }
    & "$work\SessionTests.exe"
    if ($LASTEXITCODE) { throw "Session tests failed ($LASTEXITCODE)" }
    gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -O2 -static release/ScreenshotTests.c -o "$work\ScreenshotTests.exe" -luser32 -lgdi32 -ldwmapi -lole32 -lcomctl32
    if ($LASTEXITCODE) { throw 'Screenshot test compilation failed' }
    & "$work\ScreenshotTests.exe"
    if ($LASTEXITCODE) { throw "Screenshot tests failed ($LASTEXITCODE)" }
    gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -O2 -static release/ViewerColorTests.c -o "$payload\ViewerColorTests.exe" -luser32 -ladvapi32 -lgdi32 -lole32 -ldwmapi -luuid -lcomctl32 -lwindowscodecs
    if ($LASTEXITCODE) { throw 'Viewer test compilation failed' }
    & "$payload\ViewerColorTests.exe"
    if ($LASTEXITCODE) { throw "Viewer tests failed ($LASTEXITCODE)" }
    & "$work\Tests.exe"
    if ($LASTEXITCODE) { throw 'Updater tests failed' }
    & $csc /nologo /platform:x64 @refs /main:TestFeed "/out:$payload\Picarina.Update.exe" release\Updater.cs release\TestFeed.cs "$work\Build.cs"
    if ($LASTEXITCODE) { throw 'Test feed compilation failed' }
    gcc -Wall -Wextra -static release/TestHost.c -o "$payload\picarina.exe"
    if ($LASTEXITCODE) { throw 'Test host compilation failed' }
    & "$payload\picarina.exe"
    if ($LASTEXITCODE) { throw "Test host failed ($LASTEXITCODE)" }
    for ($i=0; $i -lt 100 -and !(Test-Path "$payload\restarted.txt"); $i++) { Start-Sleep -Milliseconds 100 }
    if (!(Test-Path "$payload\restarted.txt") -or (Get-Content "$payload\release.txt") -ne '1.1.0') { throw 'Restart failed' }
    Write-Output 'Offline helper handoff and restart passed'
    return
}
$compiler = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
if (!(Test-Path $compiler)) { $compiler = (Get-Command ISCC.exe).Source }
& "$PSScriptRoot\Build.ps1" -Output "$payload\picarina.exe"
Copy-Item assets/fonts/GoogleSans-*.ttf,assets/fonts/GoogleSans-OFL.txt "$payload\assets\fonts"
Set-Content "$payload\release.txt" $version -Encoding ascii
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open("$work\Picarina-portable.zip",'Create')
try {
    foreach ($file in Get-ChildItem $payload -File -Recurse) {
        $name = $file.FullName.Substring($payload.Length+1).Replace('\','/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$file.FullName,$name)
    }
} finally { $zip.Dispose() }
& "$work\Tests.exe" "$work\Picarina-portable.zip" $version
if ($LASTEXITCODE) { throw 'Release archive verification failed' }
& $compiler /Qp "/DVersion=$version" "/DPayload=$payload" release\Setup.iss
if ($LASTEXITCODE) { throw 'Installer compilation failed' }
Copy-Item "$work\Picarina-portable.zip" $dist -Force
Write-Output "Built v$version in $dist"
} finally {
    Pop-Location
}
