[Setup]
AppId=PicPaster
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
AppMutex=Local\PicPaster_SingleInstance_v1

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{userprograms}\Picarina"; Filename: "{app}\picarina.exe"

[Tasks]
Name: "explorer"; Description: "Add ""Convert with Picarina"" to the File Explorer context menu"

[Run]
Filename: "{app}\picarina.exe"; Parameters: "--register-explorer-menu"; Tasks: explorer; Flags: runhidden waituntilterminated
Filename: "{app}\picarina.exe"; Parameters: "--unregister-explorer-menu"; Tasks: not explorer; Flags: runhidden waituntilterminated

[UninstallRun]
Filename: "{app}\picarina.exe"; Parameters: "--unregister-explorer-menu"; RunOnceId: "ExplorerMenu"; Flags: runhidden waituntilterminated skipifdoesntexist

[UninstallDelete]
Type: files; Name: "{app}\.PicPaster.Worker.exe"
Type: files; Name: "{app}\.Picarina.Worker.exe"

[Code]
const
  Startup = 'Software\Microsoft\Windows\CurrentVersion\Run';

var
  PreviousDir: String;

function InitializeSetup(): Boolean;
begin
  RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\PicPaster_is1',
    'InstallLocation', PreviousDir);
  Result := True;
end;

procedure CurStepChanged(Step: TSetupStep);
var
  Cmd, OldExe, NewExe, Owner, Key: String;
  Extensions: String;
  I: Integer;
begin
  if Step <> ssPostInstall then exit;
  OldExe := ExpandConstant('{app}\picpaster.exe');
  NewExe := ExpandConstant('{app}\picarina.exe');
  if (CompareText(AddBackslash(PreviousDir), ExpandConstant('{app}\')) <> 0) or
     not FileExists(OldExe) then exit;
  Extensions := 'png,jpg,jpeg,webp,bmp,gif,ico,svg,avif,tif,tiff,jxl,';
  while Extensions <> '' do begin
    I := Pos(',', Extensions);
    Key := 'Software\Classes\SystemFileAssociations\.' + Copy(Extensions, 1, I - 1) + '\shell\PicPaster.Convert';
    Delete(Extensions, 1, I);
    if RegQueryStringValue(HKCU, Key, 'PicPasterPath', Owner) and (CompareText(Owner, OldExe) = 0) then
      RegDeleteKeyIncludingSubkeys(HKCU, Key);
  end;
  DeleteFile(ExpandConstant('{userprograms}\PicPaster.lnk'));
  if RegQueryStringValue(HKCU, Startup, 'PicPaster', Cmd) and
     (CompareText(Cmd, '"' + OldExe + '" --background') = 0) then
    if RegWriteStringValue(HKCU, Startup, 'Picarina', '"' + NewExe + '" --background') then
      RegDeleteValue(HKCU, Startup, 'PicPaster');
  if RegQueryStringValue(HKCU, Startup, 'Picarina', Cmd) and
     (CompareText(Cmd, '"' + OldExe + '" --background') = 0) then
    RegWriteStringValue(HKCU, Startup, 'Picarina', '"' + NewExe + '" --background');
  DeleteFile(OldExe);
  DeleteFile(ExpandConstant('{app}\PicPaster.Update.exe'));
  DeleteFile(ExpandConstant('{app}\picpaster_codecs.dll'));
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Cmd: String;
begin
  if (Step = usUninstall) and RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Picarina', Cmd) then
    if Pos(Lowercase(ExpandConstant('"{app}\picarina.exe"')), Lowercase(Cmd)) = 1 then
      RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Picarina');
end;
