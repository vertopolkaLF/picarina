[Setup]
AppId=PicPaster
AppName=PicPaster
AppVersion={#Version}
AppVerName=PicPaster
DefaultDirName={localappdata}\Programs\PicPaster
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\picpaster.exe
SetupIconFile=..\assets\app.ico
OutputDir=..\dist
OutputBaseFilename=PicPaster-Setup
DisableProgramGroupPage=yes
Compression=lzma2
SolidCompression=yes
AppMutex=Local\PicPaster_SingleInstance_v1

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{userprograms}\PicPaster"; Filename: "{app}\picpaster.exe"

[Tasks]
Name: "explorer"; Description: "Add ""Convert with PicPaster"" to the File Explorer context menu"

[Run]
Filename: "{app}\picpaster.exe"; Parameters: "--register-explorer-menu"; Tasks: explorer; Flags: runhidden waituntilterminated
Filename: "{app}\picpaster.exe"; Parameters: "--unregister-explorer-menu"; Tasks: not explorer; Flags: runhidden waituntilterminated

[UninstallRun]
Filename: "{app}\picpaster.exe"; Parameters: "--unregister-explorer-menu"; RunOnceId: "ExplorerMenu"; Flags: runhidden waituntilterminated skipifdoesntexist

[UninstallDelete]
Type: files; Name: "{app}\.PicPaster.Worker.exe"

[Code]
procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Cmd: String;
begin
  if (Step = usUninstall) and RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'PicPaster', Cmd) then
    if Pos(Lowercase(ExpandConstant('"{app}\picpaster.exe"')), Lowercase(Cmd)) = 1 then
      RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'PicPaster');
end;
