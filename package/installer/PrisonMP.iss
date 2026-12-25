; The Windows installer. tools/package.ps1 builds it from the same folders as the
; zips, with ISCC (Inno Setup 6.3 or later) and these defines:
;   Version   0.1.2
;   Package   the folder that goes into the main zip
;   Nui       the prisonmp_nui folder that goes into the -nui.zip
; and, for a signed release, SignedUninstallerDir: where the uninstaller is
; signed (tools/signing.ps1).

#define Site "https://hub.prison.mp"
#define Repo "https://github.com/msk-one/PrisonMP"

[Setup]
AppId={{C1F5DD0C-C790-430A-9BF2-3C6363C1B359}
AppName=PrisonMP
AppVersion={#Version}
AppPublisher=PrisonMP
AppPublisherURL={#Repo}
AppSupportURL={#Repo}/blob/v{#Version}/docs/troubleshooting.md
AppUpdatesURL={#Repo}/releases/latest
VersionInfoVersion={#Version}
UninstallDisplayName=PrisonMP
UninstallDisplayIcon={app}\PrisonMP Launcher.exe
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
DefaultDirName={autopf}\PrisonMP
DefaultGroupName=PrisonMP
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableReadyPage=yes
InfoBeforeFile=before-you-install.txt
WizardStyle=modern
ShowLanguageDialog=no
; PrepareToInstall says what to close. Closing a running game or server from
; here would cost its player or owner the last minutes.
CloseApplications=no
#ifdef SignedUninstallerDir
SignedUninstaller=yes
SignedUninstallerDir={#SignedUninstallerDir}
#endif
Compression=lzma2/max
SolidCompression=yes
LZMAUseSeparateProcess=yes

[Messages]
WizardInfoBefore=Before you install
InfoBeforeLabel=What PrisonMP changes on your PC, and how to undo it.
WizardSelectComponents=Play or host
SelectComponentsDesc=Do you want to run a server too?
FinishedHeadingLabel=PrisonMP is installed
FinishedLabel=Pick a server in the server list and press Join. PrisonMP finds the game and starts it straight into the prison.%n%nThe server list, troubleshooting and the rest are in the Start menu under PrisonMP.
SelectComponentsLabel2=Play is all you need to join servers. Choose Play and host a server to run your own on this PC as well.

[Types]
Name: "play"; Description: "Play"
Name: "host"; Description: "Play and host a server"

[Components]
Name: "game"; Description: "Join servers, with HTML pages"; Types: play host; Flags: fixed
Name: "server"; Description: "Run a server on this PC, with sample resources and a prison to start from"; Types: host

[InstallDelete]
Type: filesandordirs; Name: "{localappdata}\PrisonMP\nui"

[Files]
; install.bat and uninstall.bat are for the zip: here the launcher sets up the
; game and Windows uninstalls.
Source: "{#Package}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs; Components: game; Excludes: "\install.bat,\uninstall.bat,\scripts\install.ps1,\scripts\uninstall.ps1,\start-server.bat,\scripts\start-server.ps1,\admin-panel.bat,\scripts\admin-panel.ps1,\server.conf.example,\bin,\resources,\worlds"
Source: "{#Package}\start-server.bat"; DestDir: "{app}"; Flags: ignoreversion; Components: server
Source: "{#Package}\admin-panel.bat"; DestDir: "{app}"; Flags: ignoreversion; Components: server
Source: "{#Package}\scripts\start-server.ps1"; DestDir: "{app}\scripts"; Flags: ignoreversion; Components: server
Source: "{#Package}\scripts\admin-panel.ps1"; DestDir: "{app}\scripts"; Flags: ignoreversion; Components: server
Source: "join-server.ps1"; DestDir: "{app}\scripts"; Flags: ignoreversion; Components: server
Source: "{#Package}\server.conf.example"; DestDir: "{app}"; Flags: ignoreversion; Components: server
Source: "{#Package}\bin\*"; DestDir: "{app}\bin"; Flags: ignoreversion recursesubdirs; Components: server
Source: "{#Package}\resources\*"; DestDir: "{app}\resources"; Flags: ignoreversion recursesubdirs; Components: server
Source: "{#Package}\worlds\*"; DestDir: "{app}\worlds"; Flags: ignoreversion recursesubdirs; Components: server
; Where the game looks for the page host. The launcher finds it there and
; copies nothing.
Source: "{#Nui}\*"; DestDir: "{localappdata}\PrisonMP\nui"; Flags: ignoreversion recursesubdirs; Components: game

[Registry]
; What the launcher's --register writes.
Root: HKCU; Subkey: "Software\Classes\prisonmp"; ValueType: string; ValueName: ""; ValueData: "URL:PrisonMP"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\prisonmp"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\prisonmp\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\PrisonMP Launcher.exe"",0"
Root: HKCU; Subkey: "Software\Classes\prisonmp\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\PrisonMP Launcher.exe"" ""%1"""

[Icons]
Name: "{group}\PrisonMP server list"; Filename: "{#Site}"
Name: "{group}\Troubleshooting"; Filename: "{#Repo}/blob/v{#Version}/docs/troubleshooting.md"
Name: "{group}\Collect logs for a report"; Filename: "{app}\collect-logs.bat"; WorkingDir: "{app}"
Name: "{group}\Set up and start my server"; Filename: "{app}\start-server.bat"; WorkingDir: "{app}"; Components: server
Name: "{group}\Join my server"; Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File ""{app}\scripts\join-server.ps1"""; WorkingDir: "{app}"; IconFilename: "{app}\PrisonMP Launcher.exe"; Flags: runminimized; Components: server
Name: "{group}\My server's admin panel"; Filename: "{app}\admin-panel.bat"; WorkingDir: "{app}"; Components: server
Name: "{group}\My server's folder"; Filename: "{app}"; Components: server
Name: "{group}\Uninstall PrisonMP"; Filename: "{uninstallexe}"

[Run]
Filename: "{#Site}"; Description: "Open the server list"; Flags: postinstall shellexec nowait skipifsilent
Filename: "{app}\start-server.bat"; Description: "Set up and start my server"; WorkingDir: "{app}"; Flags: postinstall shellexec nowait skipifsilent unchecked; Components: server

[UninstallDelete]
Type: filesandordirs; Name: "{localappdata}\PrisonMP\mod-cache"
Type: files; Name: "{localappdata}\PrisonMP\launcher.ini"

[Code]
procedure CurPageChanged(CurPageID: Integer);
begin
  { The last page before the files, because there is no Ready page. }
  if CurPageID = wpSelectComponents then
    WizardForm.NextButton.Caption := SetupMessage(msgButtonInstall);
end;

function InUse(const FileName: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(FileName) then
    Exit;
  try
    Stream := TFileStream.Create(FileName, fmOpenReadWrite or fmShareDenyNone);
    Stream.Free;
  except
    Result := True;
  end;
end;

{ What has to be closed before files are replaced or removed, or nothing. The
  launcher runs as long as the game it started. }
function StillRunning(): String;
begin
  Result := '';
  if InUse(ExpandConstant('{app}\PrisonMP Launcher.exe')) or
     InUse(ExpandConstant('{localappdata}\PrisonMP\nui\prisonmp_nui.exe')) then
    Result := 'Prison Architect is still running with PrisonMP. Close the game, then choose Retry.'
  else if InUse(ExpandConstant('{app}\bin\prisonmp_server.exe')) then
    Result := 'Your PrisonMP server is still running. Type quit in its window, then choose Retry.';
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  repeat
    Result := StillRunning();
  until (Result = '') or (SuppressibleMsgBox(Result, mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY);
end;

{ The launcher's exit code, or -1 when it cannot start. }
function Launcher(const Parameters: String): Integer;
begin
  if not Exec(ExpandConstant('{app}\PrisonMP Launcher.exe'), Parameters, '', SW_HIDE, ewWaitUntilTerminated, Result) then
    Result := -1;
end;

{ Everything that needs the launcher happens before a file is removed: it puts
  the game's own file and the player's own mods back. }
procedure RestoreGame();
var
  Problem: String;
begin
  repeat
    Problem := StillRunning();
    if (Problem = '') and (Launcher('--game-running') = 2) then
      Problem := 'Prison Architect is still running. Close the game, then choose Retry.';
    if (Problem <> '') and (SuppressibleMsgBox(Problem, mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY) then
      Abort;
  until Problem = '';
  while Launcher('--uninstall --quiet') <> 0 do
    case SuppressibleMsgBox('PrisonMP could not put the game''s own files back. The reason is in ' +
        ExpandConstant('{localappdata}\PrisonMP\logs\launcher.log') + '.' + #13#10#13#10 +
        'Ignore removes PrisonMP anyway. After that, let Steam verify the game files.',
        mbError, MB_ABORTRETRYIGNORE, IDABORT) of
      IDABORT: Abort;
      IDIGNORE: Exit;
    end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    RestoreGame()
  else if (CurUninstallStep = usPostUninstall) and FileExists(ExpandConstant('{app}\server.conf')) then
    SuppressibleMsgBox('Your server''s settings, saved prison and logs are still in ' + ExpandConstant('{app}') +
      '. Delete that folder if you no longer need them.', mbInformation, MB_OK, IDOK);
end;
