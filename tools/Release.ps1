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
if ($TestOnly) {
    & "$PSScriptRoot\Updater.ps1" -Destination $payload -Version $version -Repo $repo -Test
    & "$PSScriptRoot\Codecs.ps1" -Destination $payload -Test
    & "$PSScriptRoot\Build.ps1" -CodecCheck -Output "$payload\CodecCheck.exe"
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
    gcc -Wall -Wextra -std=c23 -O2 -static release/WaveRegionTests.c -o "$work\WaveRegionTests.exe" -lm
    if ($LASTEXITCODE) { throw 'Wave region test compilation failed' }
    & "$work\WaveRegionTests.exe"
    if ($LASTEXITCODE) { throw "Wave region tests failed ($LASTEXITCODE)" }
    gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -O2 -static release/SessionTests.c -o "$work\SessionTests.exe" -luser32 -lshell32 -ladvapi32 -lgdi32 -lole32 -loleaut32 -ldwmapi -luuid -lcomdlg32 -lcomctl32 -lcrypt32 -lwindowscodecs
    if ($LASTEXITCODE) { throw 'Session test compilation failed' }
    & "$work\SessionTests.exe"
    if ($LASTEXITCODE) { throw "Session tests failed ($LASTEXITCODE)" }
    gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -O2 -static release/ScreenshotTests.c -o "$work\ScreenshotTests.exe" -luser32 -lgdi32 -ldwmapi -lole32 -lcomctl32
    if ($LASTEXITCODE) { throw 'Screenshot test compilation failed' }
    & "$work\ScreenshotTests.exe"
    if ($LASTEXITCODE) { throw "Screenshot tests failed ($LASTEXITCODE)" }
    gcc -Wall -Wextra -Wno-unused-function -D_WIN32_WINNT=0x0A00 -std=c17 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -DCOBJMACROS -O2 -static release/RecorderAudioTests.c -o "$work\RecorderAudioTests.exe" -lole32 -lmfplat -lmfreadwrite -lmfuuid -luuid
    if ($LASTEXITCODE) { throw 'Recorder audio test compilation failed' }
    & "$work\RecorderAudioTests.exe"
    if ($LASTEXITCODE) { throw "Recorder audio tests failed ($LASTEXITCODE)" }
    & "$PSScriptRoot\Build.ps1" -ViewerTests -Output "$payload\ViewerColorTests.exe"
    $viewerTest = Start-Process -FilePath "$payload\ViewerColorTests.exe" -WindowStyle Hidden -Wait -PassThru
    if ($viewerTest.ExitCode) { throw "Viewer tests failed ($($viewerTest.ExitCode))" }
    & "$PSScriptRoot\Updater.ps1" -Destination $payload -Version $version -Repo $repo -TestFeed
    gcc -Wall -Wextra -static release/TestHost.c -o "$payload\picarina.exe"
    if ($LASTEXITCODE) { throw 'Test host compilation failed' }
    [IO.File]::WriteAllText("$payload\Picarina.Studio.exe", 'legacy')
    & "$payload\picarina.exe"
    if ($LASTEXITCODE) { throw "Test host failed ($LASTEXITCODE)" }
    for ($i=0; $i -lt 100 -and !(Test-Path "$payload\restarted.txt"); $i++) { Start-Sleep -Milliseconds 100 }
    if (!(Test-Path "$payload\restarted.txt") -or (Get-Content "$payload\release.txt") -ne '1.1.0' -or
        (Test-Path "$payload\Picarina.Studio.exe")) { throw 'Restart failed' }
    Write-Output 'Offline helper handoff and restart passed'
    return
}
$compiler = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
if (!(Test-Path $compiler)) { $compiler = (Get-Command ISCC.exe).Source }
& "$PSScriptRoot\Updater.ps1" -Destination $payload -Version $version -Repo $repo -VerifyOutput "$work\UpdaterVerify.exe"
& "$PSScriptRoot\Build.ps1" -SkipUpdater -Output "$payload\picarina.exe"
Remove-Item -LiteralPath "$payload\Picarina.Studio.exe" -Force -ErrorAction SilentlyContinue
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
& "$work\UpdaterVerify.exe" "$work\Picarina-portable.zip" $version
if ($LASTEXITCODE) { throw 'Release archive verification failed' }
& $compiler /Qp "/DVersion=$version" "/DPayload=$payload" release\Setup.iss
if ($LASTEXITCODE) { throw 'Installer compilation failed' }
Copy-Item "$work\Picarina-portable.zip" $dist -Force
Write-Output "Built v$version in $dist"
} finally {
    Pop-Location
}
