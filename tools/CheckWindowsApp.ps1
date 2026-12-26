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
    # PE32+ data directory 14 contains the CLR descriptor.
    $reader.BaseStream.Position = $pe + 24
    if ($reader.ReadUInt16() -ne 0x20b) { throw "Expected PE32+ in $path" }
    $reader.BaseStream.Position = $pe + 24 + 112 + 14*8
    if ($reader.ReadUInt64() -ne 0) { throw "Managed runtime dependency in $path" }
} finally { $reader.Dispose() }

if (!('PicarinaIconCheck' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class PicarinaIconCheck {
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    public static extern uint ExtractIconEx(string file, int index, IntPtr large, IntPtr small, uint count);
}
'@
}
if ([PicarinaIconCheck]::ExtractIconEx($path, -1, [IntPtr]::Zero, [IntPtr]::Zero, 0) -ne 1) {
    throw "Expected one application icon group in $path"
}
Write-Output "Windows GUI and shell icon verified in $path"
