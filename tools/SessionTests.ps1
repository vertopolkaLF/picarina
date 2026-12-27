param([Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -O2 -static "$PSScriptRoot\..\release\SessionTests.c" -o "$Work\SessionTests.exe" -luser32 -lshell32 -ladvapi32 -lgdi32 -lole32 -loleaut32 -ldwmapi -luuid -lcomdlg32 -lcomctl32 -lcrypt32 -lwindowscodecs
if ($LASTEXITCODE) { throw 'Session test compilation failed' }
& "$Work\SessionTests.exe"
if ($LASTEXITCODE) { throw "Session tests failed ($LASTEXITCODE)" }
