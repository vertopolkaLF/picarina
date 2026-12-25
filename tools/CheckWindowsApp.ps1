param([Parameter(Mandatory)][string]$Exe)
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path -LiteralPath $Exe).Path
$reader = [IO.BinaryReader]::new([IO.File]::OpenRead($path))
try {
    $reader.BaseStream.Position = 0x3c
    $pe = $reader.ReadUInt32()
    # PE signature, COFF header, then Subsystem at offset 68 in the optional header.
    $reader.BaseStream.Position = $pe + 24 + 68
    if ($reader.ReadUInt16() -ne 2) { throw "Expected Windows GUI subsystem in $path" }
} finally { $reader.Dispose() }

if (!('PicPasterIconCheck' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class PicPasterIconCheck {
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    public static extern uint ExtractIconEx(string file, int index, IntPtr large, IntPtr small, uint count);
}
'@
}
if ([PicPasterIconCheck]::ExtractIconEx($path, -1, [IntPtr]::Zero, [IntPtr]::Zero, 0) -ne 1) {
    throw "Expected one application icon group in $path"
}
Write-Output "Windows GUI and shell icon verified in $path"
