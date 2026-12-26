[Setup]
AppId=Picarina
AppName=Picarina
AppVersion={#Version}
AppVerName=Picarina
DefaultDirName={localappdata}\Programs\Picarina
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\picarina.exe
SetupIconFile=..\assets\app.ico
OutputDir=..\dist
OutputBaseFilename=Picarina-Setup
DisableProgramGroupPage=yes
Compression=lzma2
SolidCompression=yes
AppMutex=Local\Picarina_SingleInstance_v1

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"

[CustomMessages]
en.ExplorerMenu=Add View and Convert commands to the File Explorer context menu
ru.ExplorerMenu=Добавить команды просмотра и конвертации в контекстное меню Проводника
en.ViewerDefaults=Choose image types for Picarina in Windows Settings
ru.ViewerDefaults=Выбрать типы изображений для Picarina в параметрах Windows

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{userprograms}\Picarina"; Filename: "{app}\picarina.exe"

[Tasks]
Name: "explorer"; Description: "{cm:ExplorerMenu}"

[Run]
Filename: "{app}\picarina.exe"; Parameters: "--register-viewer"; Flags: runhidden waituntilterminated
Filename: "{app}\picarina.exe"; Parameters: "--register-explorer-menu"; Tasks: explorer; Flags: runhidden waituntilterminated
Filename: "{app}\picarina.exe"; Parameters: "--unregister-explorer-menu"; Tasks: not explorer; Flags: runhidden waituntilterminated
Filename: "{app}\picarina.exe"; Parameters: "--viewer-defaults"; Description: "{cm:ViewerDefaults}"; Flags: postinstall nowait skipifsilent unchecked

[UninstallRun]
Filename: "{app}\picarina.exe"; Parameters: "--unregister-previews"; RunOnceId: "ExplorerPreviews"; Flags: runhidden waituntilterminated skipifdoesntexist
Filename: "{app}\picarina.exe"; Parameters: "--unregister-viewer"; RunOnceId: "ImageViewer"; Flags: runhidden waituntilterminated skipifdoesntexist
Filename: "{app}\picarina.exe"; Parameters: "--unregister-explorer-menu"; RunOnceId: "ExplorerMenu"; Flags: runhidden waituntilterminated skipifdoesntexist

[InstallDelete]
Type: files; Name: "{app}\Picarina.Studio.exe"
Type: files; Name: "{app}\.Picarina.Worker.exe"

[UninstallDelete]
Type: files; Name: "{app}\.Picarina.Worker.exe"
Type: files; Name: "{app}\Picarina.Studio.exe"

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  Cmd: String;
begin
  if (CurStep = ssPostInstall) and
    RegQueryStringValue(HKCU, 'Software\Classes\picarina\shell\open\command', '', Cmd) and
    (Lowercase(Cmd) = Lowercase(ExpandConstant('"{app}\Picarina.Studio.exe" --link "%1"'))) then
      RegWriteStringValue(HKCU, 'Software\Classes\picarina\shell\open\command', '',
        ExpandConstant('"{app}\picarina.exe" --link "%1"'));
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Cmd: String;
begin
  if (Step = usUninstall) and
    RegQueryStringValue(HKCU, 'Software\Classes\picarina\shell\open\command', '', Cmd) and
    ((Lowercase(Cmd) = Lowercase(ExpandConstant('"{app}\picarina.exe" --link "%1"'))) or
     (Lowercase(Cmd) = Lowercase(ExpandConstant('"{app}\Picarina.Studio.exe" --link "%1"')))) then
      RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Classes\picarina');
  if (Step = usUninstall) and RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Picarina', Cmd) then
    if Pos(Lowercase(ExpandConstant('"{app}\picarina.exe"')), Lowercase(Cmd)) = 1 then
      RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Picarina');
end;
