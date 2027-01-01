; The Windows installer. tools/package.ps1 builds it from the same folders as the
; zips, with ISCC (Inno Setup 6.7 or later) and these defines:
;   Version   0.3.6
;   Package   the folder that goes into the main zip
;   Nui       the prisonmp_nui folder that goes into the -nui.zip
;   Art       the folder art.ps1 drew the pictures into
;   Samples   the list samples.ps1 wrote

; The mark tells the list that this PrisonMP takes a player name in a join link.
; The launcher opens the same address.
#define ServerList "https://hub.prison.mp/#names"
#define Repo "https://github.com/msk-one/PrisonMP"
#define Docs Repo + "/blob/v" + Version + "/docs/troubleshooting.md"
#define Changes Docs + "#what-does-prisonmp-change-on-my-pc"
#define Id "C1F5DD0C-C790-430A-9BF2-3C6363C1B359"

[Setup]
AppId={{{#Id}}
AppName=PrisonMP
AppVersion={#Version}
AppVerName=PrisonMP {#Version}
AppPublisher=PrisonMP
AppPublisherURL={#Repo}
AppSupportURL={#Docs}
AppUpdatesURL={#Repo}/releases/latest
VersionInfoVersion={#Version}
UninstallDisplayName=PrisonMP
UninstallDisplayIcon={uninstallexe}
SetupIconFile=PrisonMP.ico
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
DefaultDirName={autopf}\PrisonMP
DefaultGroupName=PrisonMP
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableReadyPage=yes
DisableWelcomePage=no
WizardStyle=modern dark hidebevels
WizardBackColor=#101317
WizardImageFile={#Art}\side-*.png
WizardImageBackColor=#101317
WizardSmallImageFile={#Art}\mark-*.png
WizardSmallImageBackColor=#101317
ShowLanguageDialog=no
; PrepareToInstall says what to close. Closing a running game or server from
; here would cost its player or owner the last minutes.
CloseApplications=no
Compression=lzma2/max
SolidCompression=yes
LZMAUseSeparateProcess=yes

[Messages]
SetupAppTitle=PrisonMP
SetupWindowTitle=PrisonMP {#Version}
ExitSetupTitle=PrisonMP
ExitSetupMessage=The installer is not done yet.%n%nLeave anyway?
WizardPreparing=Before the install
PreparingDesc=Nothing has been installed yet.
CannotContinue=Press Back when you are ready to go on, or Cancel to leave.
AbortRetryIgnoreCancel=Cancel
WizardInstalling=Setting up PrisonMP
InstallingLabel=This takes less than a minute.
FinishedHeadingLabel=PrisonMP is installed
UninstallAppTitle=PrisonMP
UninstallAppFullTitle=Remove %1
ConfirmUninstall=Remove %1 from this PC?%n%nThis puts the game's own file and your own mods back. Your player identity stays, so servers still know you if you come back.
WizardUninstalling=Removing PrisonMP
UninstallStatusLabel=This takes a few seconds.
StatusUninstalling=Putting your game back and removing %1...
UninstalledAll=PrisonMP is removed.%n%nIf something did not work for you, please tell us: github.com/msk-one/PrisonMP/issues
UninstalledMost=PrisonMP is removed, but Windows held on to a few files. You can delete %localappdata%\Programs\PrisonMP yourself.

[Types]
Name: "play"; Description: "Play"
Name: "host"; Description: "Play and host a server"

[Components]
Name: "game"; Description: "Join servers, with HTML pages"; Types: play host; Flags: fixed
Name: "server"; Description: "Run a server on this PC, with sample resources and a prison to start from"; Types: host

[InstallDelete]
Type: filesandordirs; Name: "{localappdata}\PrisonMP\nui"
; What the entry PrisonMP was called up to 0.2.0.
Type: files; Name: "{group}\PrisonMP server list.url"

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
; Never over a sample its owner changed.
Source: "{#Package}\resources\*"; DestDir: "{app}\resources"; Flags: ignoreversion recursesubdirs; Components: server; Check: MayReplace
Source: "{#Package}\worlds\*"; DestDir: "{app}\worlds"; Flags: ignoreversion recursesubdirs; Components: server; Check: MayReplace
Source: "{#Samples}"; DestName: "samples.txt"; Flags: dontcopy
; Where the game looks for the page host. The launcher finds it there and
; copies nothing.
Source: "{#Nui}\*"; DestDir: "{localappdata}\PrisonMP\nui"; Flags: ignoreversion recursesubdirs; Components: game

[Registry]
; What the launcher's --register writes. It says why there are two keys.
Root: HKCU; Subkey: "Software\Classes\prisonmp"; ValueType: string; ValueName: ""; ValueData: "URL:PrisonMP"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\prisonmp"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\prisonmp\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\PrisonMP Launcher.exe"",0"
Root: HKCU; Subkey: "Software\Classes\prisonmp\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\PrisonMP Launcher.exe"" ""%1"""
Root: HKCU; Subkey: "Software\Classes\prisonmp\CurVer"; ValueType: string; ValueName: ""; ValueData: "PrisonMP.Link"
Root: HKCU; Subkey: "Software\Classes\PrisonMP.Link"; ValueType: string; ValueName: ""; ValueData: "URL:PrisonMP"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\PrisonMP.Link"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\PrisonMP.Link"; ValueType: string; ValueName: "Launcher"; ValueData: "{app}\PrisonMP Launcher.exe"
Root: HKCU; Subkey: "Software\Classes\PrisonMP.Link"; ValueType: string; ValueName: "Release"; ValueData: "{#Version}"
Root: HKCU; Subkey: "Software\Classes\PrisonMP.Link\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\PrisonMP Launcher.exe"",0"
Root: HKCU; Subkey: "Software\Classes\PrisonMP.Link\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\PrisonMP Launcher.exe"" ""%1"""

[Icons]
; The one thing to open for a player: the launcher takes the join links back if
; an older copy has them, and opens the server list.
Name: "{group}\PrisonMP"; Filename: "{app}\PrisonMP Launcher.exe"; WorkingDir: "{app}"; Comment: "Open the server list"
Name: "{autodesktop}\PrisonMP"; Filename: "{app}\PrisonMP Launcher.exe"; WorkingDir: "{app}"; Comment: "Open the server list"; Check: WantsDesktopIcon
Name: "{group}\Change my player name"; Filename: "{app}\PrisonMP Launcher.exe"; Parameters: "--name"; WorkingDir: "{app}"
Name: "{group}\Troubleshooting"; Filename: "{#Docs}"
Name: "{group}\What PrisonMP changes on my PC"; Filename: "{#Changes}"
Name: "{group}\Collect logs for a report"; Filename: "{app}\collect-logs.bat"; WorkingDir: "{app}"
Name: "{group}\Set up and start my server"; Filename: "{app}\start-server.bat"; WorkingDir: "{app}"; Components: server
Name: "{group}\Join my server"; Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File ""{app}\scripts\join-server.ps1"""; WorkingDir: "{app}"; IconFilename: "{app}\PrisonMP Launcher.exe"; Flags: runminimized; Components: server
Name: "{group}\My server's admin panel"; Filename: "{app}\admin-panel.bat"; WorkingDir: "{app}"; Components: server
Name: "{group}\My server's folder"; Filename: "{app}"; Components: server
Name: "{group}\Uninstall PrisonMP"; Filename: "{uninstallexe}"

[Run]
; The finish page shows these two as buttons, in this order in its RunList.
Filename: "{#ServerList}"; Description: "Open the server list"; Flags: postinstall shellexec nowait skipifsilent
Filename: "{app}\start-server.bat"; Description: "Set up my server"; WorkingDir: "{app}"; Flags: postinstall shellexec nowait skipifsilent unchecked; Components: server
; An update the launcher started: the launcher opens again and carries on, with
; the server list or with the server the player had pressed Join on.
Filename: "{app}\PrisonMP Launcher.exe"; Parameters: "{code:CarryOn}"; WorkingDir: "{app}"; Flags: nowait; Check: FromLauncher

[UninstallDelete]
Type: filesandordirs; Name: "{localappdata}\PrisonMP\mod-cache"
Type: files; Name: "{localappdata}\PrisonMP\launcher.ini"
Type: files; Name: "{app}\samples.txt"

[Code]
const
  Back = $171310;     { #101317, as BGR like every color here }
  Track = $352C26;    { #262c35 }
  Light = $E3E9EC;    { #ece9e3 }
  Muted = $ADA198;    { #98a1ad }
  Accent = $1A7AFF;   { #ff7a1a }
  AccentInk = $050F1A; { #1a0f05 }
  NeededMB = 450;

var
  Installed: String;
  HostCheck: TNewCheckBox;
  MainButton, HostMark: TBitmapButton;
  Bar: TPanel;
  SmallPrint: TNewStaticText;
  Samples, Changed, Aside: TStringList;

{ High contrast mode turns the dark style off, and then these colors too. }
procedure Paint(Control: TNewStaticText; Color: TColor);
begin
  if not IsDarkInstallMode then
    Exit;
  Control.StyleElements := Control.StyleElements - [seFont];
  Control.Font.Color := Color;
end;

function AddText(const Caption: String; Color: TColor; Bold: Boolean; Top: Integer; Page: TWinControl; Above: TControl): TNewStaticText;
begin
  Result := TNewStaticText.Create(WizardForm);
  Result.Parent := Page;
  Result.AutoSize := False;
  Result.WordWrap := True;
  Result.Left := Above.Left;
  Result.Width := Above.Width;
  Result.Top := Top;
  Result.Caption := Caption;
  if Bold then
    Result.Font.Style := [fsBold];
  Paint(Result, Color);
  WizardForm.AdjustLabelHeight(Result);
end;

procedure OpenChanges(Sender: TObject);
var
  Error: Integer;
begin
  ShellExec('open', '{#Changes}', '', '', SW_SHOWNORMAL, ewNoWait, Error);
end;

function Blend(Color, Under: TColor; Share, Whole: Integer): TColor;
begin
  Result := (((Color and $FF) * Share + (Under and $FF) * (Whole - Share)) div Whole) or
    ((((Color shr 8) and $FF) * Share + ((Under shr 8) and $FF) * (Whole - Share)) div Whole) shl 8 or
    ((((Color shr 16) and $FF) * Share + ((Under shr 16) and $FF) * (Whole - Share)) div Whole) shl 16;
end;

{ The orange button of the server list, with an edge as smooth as the pictures.
  The dark style has no such button and shows its check mark in blue, so these
  lie on top of the real controls. Those keep the keyboard, and they are what a
  screen reader or a script finds. }
procedure DrawOrange(Button: TBitmapButton; Left, Top, Width, Height, Radius: Integer; const Caption: String);
var
  Picture: TBitmap;
  X, Y, I, J, DX, DY, Inside: Integer;
  Edge: TColor;
begin
  Picture := TBitmap.Create;
  try
    Picture.Width := Width;
    Picture.Height := Height;
    Picture.Canvas.Brush.Color := Accent;
    Picture.Canvas.Pen.Color := Accent;
    Picture.Canvas.Rectangle(0, 0, Width, Height);
    for X := 0 to Radius - 1 do
      for Y := 0 to Radius - 1 do begin
        Inside := 0;
        for I := 0 to 3 do
          for J := 0 to 3 do begin
            DX := 8 * (Radius - X) - 2 * I - 1;
            DY := 8 * (Radius - Y) - 2 * J - 1;
            if DX * DX + DY * DY <= 64 * Radius * Radius then
              Inside := Inside + 1;
          end;
        Edge := Blend(Accent, Back, Inside, 16);
        Picture.Canvas.Pixels[X, Y] := Edge;
        Picture.Canvas.Pixels[Width - 1 - X, Y] := Edge;
        Picture.Canvas.Pixels[X, Height - 1 - Y] := Edge;
        Picture.Canvas.Pixels[Width - 1 - X, Height - 1 - Y] := Edge;
      end;
    Picture.Canvas.Font.Assign(WizardForm.NextButton.Font);
    Picture.Canvas.Font.Color := AccentInk;
    Picture.Canvas.Font.Style := [fsBold];
    Picture.Canvas.Brush.Style := bsClear;
    Picture.Canvas.TextOut((Width - Picture.Canvas.TextWidth(Caption)) div 2, (Height - Picture.Canvas.TextHeight(Caption)) div 2, Caption);
    Button.Bitmap := Picture;
  finally
    Picture.Free;
  end;
  Button.Caption := Caption;
  { It keeps two pixels around its picture for the focus frame. }
  Button.SetBounds(Left - 2, Top - 2, Width + 4, Height + 4);
  Button.BringToFront;
end;

function AddOrange(Page: TWinControl; Click: TNotifyEvent): TBitmapButton;
begin
  Result := TBitmapButton.Create(WizardForm);
  Result.Parent := Page;
  Result.Visible := False;
  Result.TabStop := False;
  Result.Cursor := crHand;
  Result.OnClick := Click;
end;

procedure ShowMainButton(const Caption: String);
begin
  WizardForm.NextButton.Caption := Caption;
  MainButton.Visible := IsDarkInstallMode and (Caption <> '');
  with WizardForm.NextButton do
    if MainButton.Visible then
      DrawOrange(MainButton, Left, Top, Width, Height, ScaleY(5), Caption);
end;

procedure PressNext(Sender: TObject);
begin
  WizardForm.NextButton.OnClick(WizardForm.NextButton);
end;

{ Leaves the finish page with only one of the [Run] entries, or with none. }
procedure FinishWith(Entry: Integer);
var
  I: Integer;
begin
  for I := 0 to WizardForm.RunList.Items.Count - 1 do
    WizardForm.RunList.Checked[I] := I = Entry;
end;

procedure FinishOnly(Sender: TObject);
begin
  FinishWith(TComponent(Sender).Tag);
  PressNext(Sender);
end;

function AddFinishButton(const Caption: String; Entry, Right: Integer): TNewButton;
begin
  Result := TNewButton.Create(WizardForm);
  Result.Parent := WizardForm;
  Result.Caption := Caption;
  Result.Width := WizardForm.CalculateButtonWidth([Caption]);
  Result.Height := WizardForm.NextButton.Height;
  Result.Top := WizardForm.NextButton.Top;
  Result.Left := Right - Result.Width;
  Result.Tag := Entry;
  Result.OnClick := @FinishOnly;
end;

{ Says what PrisonMP is not, next to the buttons of the welcome page. }
procedure AddSmallPrint();
begin
  SmallPrint := TNewStaticText.Create(WizardForm);
  SmallPrint.Parent := WizardForm;
  SmallPrint.Caption := 'Not affiliated with Introversion Software or Paradox Interactive.';
  SmallPrint.Left := ScaleX(12);
  SmallPrint.Top := WizardForm.NextButton.Top + (WizardForm.NextButton.Height - SmallPrint.Height) div 2;
  Paint(SmallPrint, Muted);
end;

{ A link that Tab reaches, in a color that can be read on the dark page. }
function AddLink(const Caption: String; Left: Integer; Page: TWinControl; Click: TNotifyEvent): TBitmapButton;
var
  Picture: TBitmap;
begin
  Result := TBitmapButton.Create(WizardForm);
  Result.Parent := Page;
  Picture := TBitmap.Create;
  try
    Picture.Canvas.Font.Assign(WizardForm.WelcomeLabel2.Font);
    Picture.Canvas.Font.Style := [fsUnderline];
    if IsDarkInstallMode then begin
      Picture.Canvas.Font.Color := Accent;
      Picture.Canvas.Brush.Color := Back;
    end else begin
      Picture.Canvas.Font.Color := clWindowText;
      Picture.Canvas.Brush.Color := clWindow;
    end;
    Picture.Width := Picture.Canvas.TextWidth(Caption);
    Picture.Height := Picture.Canvas.TextHeight(Caption);
    Picture.Canvas.TextOut(0, 0, Caption);
    Result.Bitmap := Picture;
    Result.SetBounds(Left - 2, 0, Picture.Width + 4, Picture.Height + 4);
  finally
    Picture.Free;
  end;
  Result.Caption := Caption;
  Result.Cursor := crHand;
  Result.OnClick := Click;
end;

procedure OpenNews(Sender: TObject);
var
  Error: Integer;
begin
  ShellExec('open', '{#Repo}/releases/tag/v{#Version}', '', '', SW_SHOWNORMAL, ewNoWait, Error);
end;

procedure ToggleHost(Sender: TObject);
begin
  HostCheck.Checked := not HostCheck.Checked;
end;

procedure HostChanged(Sender: TObject);
begin
  HostMark.Visible := IsDarkInstallMode and HostCheck.Visible and HostCheck.Checked;
end;

procedure BuildWelcome();
var
  Page: TWinControl;
  Head, Body, Honest: TNewStaticText;
  Link: TBitmapButton;
  Top, Box, I: Integer;
  Titles, Texts: TArrayOfString;
begin
  Page := WizardForm.WelcomePage;
  Head := WizardForm.WelcomeLabel1;
  Body := WizardForm.WelcomeLabel2;
  Paint(Head, Light);
  Paint(Body, Light);
  if Installed = '' then begin
    Head.Caption := 'Play Prison Architect together';
    Body.Caption := 'PrisonMP adds multiplayer to Prison Architect. Up to 8 players build and run one prison at the same time. You need the game on Steam.';
    Titles := ['Joining', 'The prison stays on the server', 'Servers differ', 'Mods'];
    Texts := ['Pick a server on the list in your browser and press Join. The game starts in that prison.',
      'It keeps running there, so your friends can play while you are away.',
      'Each server can run its own scripts and rules.',
      'You get a server''s mods when you join and your own back when you leave.'];
  end else begin
    if Installed = '{#Version}' then begin
      Head.Caption := 'Install PrisonMP again?';
      Body.Caption := 'You already have PrisonMP {#Version}. Installing it again repairs it when a file is missing.';
    end else begin
      Head.Caption := 'Update PrisonMP';
      Body.Caption := 'You have PrisonMP ' + Installed + '. This installs {#Version} over it. It takes less than a minute.';
    end;
    Titles := ['What is kept'];
    Texts := ['Your player identity and settings are kept.'];
    if WizardIsComponentSelected('server') then
      Texts[0] := 'Your player identity and settings are kept, and so are your server''s settings, saves, bans and the samples you changed.';
  end;
  WizardForm.AdjustLabelHeight(Head);
  Body.Top := Head.Top + Head.Height + ScaleY(8);
  WizardForm.AdjustLabelHeight(Body);
  Top := Body.Top + Body.Height + ScaleY(14);
  for I := 0 to GetArrayLength(Titles) - 1 do begin
    Top := Top + AddText(Titles[I], Accent, True, Top, Page, Head).Height + ScaleY(1);
    Top := Top + AddText(Texts[I], Muted, False, Top, Page, Head).Height + ScaleY(9);
  end;

  if (Installed <> '') and (Installed <> '{#Version}') then
    AddLink('What is new in {#Version}', Head.Left, Page, @OpenNews).Top := Top;
  Link := AddLink('What PrisonMP changes on your PC', Head.Left, Page, @OpenChanges);
  Link.Top := Page.ClientHeight - Link.Height - ScaleY(6);
  Honest := AddText('To join, PrisonMP swaps one file of the game and keeps the original. Uninstalling puts it back.', Muted, False, 0, Page, Head);
  Honest.Top := Link.Top - Honest.Height - ScaleY(2);

  HostCheck := TNewCheckBox.Create(WizardForm);
  HostCheck.Parent := Page;
  HostCheck.Caption := 'I also want to run a server on this PC';
  HostCheck.Left := Head.Left;
  HostCheck.Width := Head.Width;
  HostCheck.Height := ScaleY(19);
  HostCheck.Top := Honest.Top - HostCheck.Height - ScaleY(10);
  HostCheck.Checked := WizardIsComponentSelected('server');
  HostCheck.Visible := (Installed = '') or not HostCheck.Checked;
  Box := ScaleX(13);
  HostMark := AddOrange(Page, @ToggleHost);
  DrawOrange(HostMark, HostCheck.Left + ScaleX(1), HostCheck.Top + (HostCheck.Height - Box) div 2, Box, Box, ScaleY(2), #$2713);
  HostCheck.OnClick := @HostChanged;
  HostChanged(HostCheck);
end;

{ The progress and "close the game first" pages get the picture and the headings
  of the welcome page, so the wizard looks the same from start to end. }
procedure BuildInner();
var
  Side: TBitmapImage;
  Left, Width: Integer;
begin
  Side := TBitmapImage.Create(WizardForm);
  Side.Parent := WizardForm.InnerPage;
  Side.SetBounds(WizardForm.WizardBitmapImage.Left, WizardForm.WizardBitmapImage.Top, WizardForm.WizardBitmapImage.Width, WizardForm.WizardBitmapImage.Height);
  Side.Stretch := True;
  Side.PngImage := WizardForm.WizardBitmapImage.PngImage;
  Left := WizardForm.WelcomeLabel1.Left;
  Width := WizardForm.WelcomeLabel1.Width;
  WizardForm.WizardSmallBitmapImage.Visible := False;
  WizardForm.MainPanel.SetBounds(Left, 0, Width, WizardForm.WelcomeLabel1.Top + ScaleY(64));
  WizardForm.PageNameLabel.Font.Assign(WizardForm.WelcomeLabel1.Font);
  WizardForm.PageNameLabel.SetBounds(0, WizardForm.WelcomeLabel1.Top, Width, ScaleY(28));
  WizardForm.PageDescriptionLabel.SetBounds(0, WizardForm.WelcomeLabel1.Top + ScaleY(34), Width, ScaleY(20));
  Paint(WizardForm.PageNameLabel, Light);
  Paint(WizardForm.PageDescriptionLabel, Muted);
  WizardForm.InnerNotebook.SetBounds(Left, WizardForm.MainPanel.Height + ScaleY(12), Width, WizardForm.InnerPage.ClientHeight - WizardForm.MainPanel.Height - ScaleY(12));
end;

procedure BuildInstalling();
var
  Gauge: TNewProgressBar;
  Rail: TPanel;
begin
  Gauge := WizardForm.ProgressGauge;
  WizardForm.StatusLabel.Visible := False;
  WizardForm.FilenameLabel.Visible := False;
  Gauge.SetBounds(0, 0, Gauge.Parent.ClientWidth, ScaleY(10));
  AddText('After this, pick a server on the list and press Join. If your browser asks whether it may open PrisonMP, say yes.', Muted, False,
    Gauge.Top + Gauge.Height + ScaleY(16), Gauge.Parent, Gauge);
  if not IsDarkInstallMode then
    Exit;
  Rail := TPanel.Create(WizardForm);
  Rail.Parent := Gauge.Parent;
  Rail.StyleElements := [];
  Rail.ParentBackground := False;
  Rail.BevelOuter := bvNone;
  Rail.Color := Track;
  Rail.SetBounds(Gauge.Left, Gauge.Top, Gauge.Width, Gauge.Height);
  Rail.BringToFront;
  Bar := TPanel.Create(WizardForm);
  Bar.Parent := Rail;
  Bar.StyleElements := [];
  Bar.ParentBackground := False;
  Bar.BevelOuter := bvNone;
  Bar.Color := Accent;
  Bar.SetBounds(0, 0, 0, Rail.Height);
end;

{ samples.txt in the install folder has a line "SHA-256 path" for every version of
  every sample the installers brought here. The one in this installer knows the older
  releases, which left no such list. }
procedure ReadSamples(const FileName: String; Known: TStringList);
var
  Lines: TArrayOfString;
  I: Integer;
begin
  if LoadStringsFromFile(FileName, Lines) then
    for I := 0 to GetArrayLength(Lines) - 1 do
      if Length(Lines[I]) > 65 then
        Known.Add(Lines[I]);
end;

{ A resource counts as a whole, so that old and new files never mix in it. }
function SampleOf(const Path: String): String;
var
  Name: String;
begin
  Result := Path;
  if Pos('resources\', Path) <> 1 then
    Exit;
  Name := Copy(Path, 11, Length(Path));
  if Pos('\', Name) > 0 then
    Result := 'resources\' + Copy(Name, 1, Pos('\', Name) - 1);
end;

{ Fills Changed with the samples that are not as an installer left them. }
procedure FindChanged(Known: TStringList);
var
  Path, Hash: String;
  I: Integer;
begin
  Changed := TStringList.Create;
  Changed.Sorted := True;
  Changed.Duplicates := dupIgnore;
  for I := 0 to Known.Count - 1 do begin
    Path := Copy(Known[I], 66, Length(Known[I]));
    if not FileExists(ExpandConstant('{app}\') + Path) then
      Continue;
    try
      Hash := GetSHA256OfFile(ExpandConstant('{app}\') + Path);
    except
      Hash := '';
    end;
    if Known.IndexOf(Hash + ' ' + Path) < 0 then
      Changed.Add(SampleOf(Path));
  end;
  Log('Samples their owner changed: ' + Changed.CommaText);
end;

function NewKnown(): TStringList;
begin
  Result := TStringList.Create;
  Result.Sorted := True;
  Result.Duplicates := dupIgnore;
end;

{ Looks before the first file. The list is saved right away, so an update that
  stops half way does not make its own files look like changed ones. A folder
  that is not there yet has to wait: the uninstaller only removes one that Setup
  made itself. }
procedure CurStepChanged(CurStep: TSetupStep);
begin
  if not WizardIsComponentSelected('server') then
    Exit;
  if CurStep = ssInstall then begin
    Samples := NewKnown();
    ReadSamples(ExpandConstant('{app}\samples.txt'), Samples);
    ExtractTemporaryFile('samples.txt');
    ReadSamples(ExpandConstant('{tmp}\samples.txt'), Samples);
    FindChanged(Samples);
  end;
  if (CurStep = ssPostInstall) or ((CurStep = ssInstall) and DirExists(ExpandConstant('{app}'))) then
    Samples.SaveToFile(ExpandConstant('{app}\samples.txt'));
end;

{ Somebody who removed the icon does not get it again with the next update. }
function WantsDesktopIcon(): Boolean;
begin
  Result := (GetPreviousData('DesktopIcon', '') = '') or FileExists(ExpandConstant('{autodesktop}\PrisonMP.lnk'));
end;

procedure RegisterPreviousData(PreviousDataKey: Integer);
begin
  SetPreviousData(PreviousDataKey, 'DesktopIcon', 'offered');
end;

function MayReplace(): Boolean;
begin
  Result := (Changed = nil) or
    (Changed.IndexOf(SampleOf(Copy(ExpandConstant(CurrentFilename), Length(ExpandConstant('{app}\')) + 1, 1000))) < 0);
end;

{ For the finish page: which samples stayed as they were, or nothing. }
function ChangedNote(): String;
var
  I: Integer;
begin
  Result := '';
  if (Changed = nil) or (Changed.Count = 0) then
    Exit;
  for I := 0 to Changed.Count - 1 do begin
    if I > 0 then
      Result := Result + ', ';
    Result := Result + ExtractFileName(Changed[I]);
  end;
  Result := 'Samples you changed were left alone: ' + Result +
    '. To get a new one as well, rename yours and run the installer again.' + #13#10#13#10;
end;

procedure BuildFinished();
var
  Heading, Text, Main: String;
  Right: Integer;
begin
  Right := WizardForm.CancelButton.Left + WizardForm.CancelButton.Width;
  Right := AddFinishButton('Close', -1, Right).Left - ScaleX(8);
  Heading := 'PrisonMP is installed';
  Text := 'Open the server list, pick a server and press Join. The game starts in that prison. If your browser asks whether it may open PrisonMP, say yes.';
  Main := 'Open the server list';
  if WizardIsComponentSelected('server') then begin
    Heading := 'PrisonMP and your server are installed';
    Text := 'To play on another server: ' + Text;
    Right := AddFinishButton(Main, 0, Right).Left - ScaleX(8);
    FinishWith(1);
    if FileExists(ExpandConstant('{app}\server.conf')) then begin
      Main := 'Start my server';
      Text := 'Your server is up to date. Its settings and its prison are as you left them.' + #13#10#13#10 + ChangedNote() + Text;
    end else begin
      Main := 'Set up my server';
      Text := 'Your server asks you for a join password when it starts for the first time. Friends outside your home also need UDP port 27150 forwarded in your router. Troubleshooting in the Start menu shows how.' + #13#10#13#10 + ChangedNote() + Text;
    end;
  end;
  WizardForm.FinishedHeadingLabel.Caption := Heading;
  WizardForm.AdjustLabelHeight(WizardForm.FinishedHeadingLabel);
  WizardForm.FinishedLabel.Caption := Text + #13#10#13#10 + 'Next time, open PrisonMP on your desktop or in the Start menu. It takes you to the server list.';
  WizardForm.FinishedLabel.Top := WizardForm.FinishedHeadingLabel.Top + WizardForm.FinishedHeadingLabel.Height + ScaleY(8);
  WizardForm.AdjustLabelHeight(WizardForm.FinishedLabel);
  Paint(WizardForm.FinishedHeadingLabel, Light);
  Paint(WizardForm.FinishedLabel, Light);
  WizardForm.RunList.Visible := False;
  WizardForm.NextButton.Width := WizardForm.CalculateButtonWidth([Main + '    ']);
  WizardForm.NextButton.Left := Right - WizardForm.NextButton.Width;
  ShowMainButton(Main);
end;

procedure InitializeWizard();
begin
  if not RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{{#Id}}_is1', 'DisplayVersion', Installed) then
    Installed := '';
  MainButton := AddOrange(WizardForm, @PressNext);
  BuildInner();
  BuildInstalling();
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  { The welcome page asks what this page would. }
  Result := PageID = wpSelectComponents;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Free, Total: Int64;
begin
  Result := True;
  if (CurPageID <> wpWelcome) or WizardSilent then
    Exit;
  if HostCheck.Checked <> WizardIsComponentSelected('server') then begin
    WizardForm.TypesCombo.ItemIndex := Ord(HostCheck.Checked);
    WizardForm.TypesCombo.OnChange(WizardForm.TypesCombo);
  end;
  if (Installed = '') and GetSpaceOnDisk64(ExpandConstant('{localappdata}'), Free, Total) and (Free < Int64(NeededMB) * 1024 * 1024) then begin
    MsgBox('PrisonMP needs about ' + IntToStr(NeededMB) + ' MB of free space on this drive. Make some room, then try again.', mbError, MB_OK);
    Result := False;
  end;
end;

{ Nothing to ask about before anything was installed. }
procedure CancelButtonClick(CurPageID: Integer; var Cancel, Confirm: Boolean);
begin
  Confirm := CurPageID <> wpWelcome;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if SmallPrint <> nil then
    SmallPrint.Visible := CurPageID = wpWelcome;
  case CurPageID of
    wpWelcome: begin
      if HostCheck = nil then begin
        BuildWelcome();
        AddSmallPrint();
      end;
      if Installed = '' then
        ShowMainButton('Install')
      else if Installed = '{#Version}' then
        ShowMainButton('Install again')
      else
        ShowMainButton('Update');
    end;
    wpFinished: BuildFinished();
  else
    MainButton.Visible := False;
  end;
end;

procedure CurInstallProgressChanged(CurProgress, MaxProgress: Integer);
begin
  if (Bar <> nil) and (MaxProgress > 0) then
    Bar.Width := MulDiv(Bar.Parent.Width, CurProgress, MaxProgress);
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
    Result := 'Prison Architect is still running with PrisonMP. Close the game, then try again.'
  else if InUse(ExpandConstant('{app}\bin\prisonmp_server.exe')) then
    Result := 'Your PrisonMP server is still running. Type quit in its window, then try again.';
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  repeat
    Result := StillRunning();
  until (Result = '') or (SuppressibleMsgBox(Result, mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY);
end;

{ The launcher runs an update with /SILENT and nobody else does: a person gets
  the pages, and a script uses /VERYSILENT. So this is an update the player
  asked the launcher for, and the launcher has ended to let its files be
  replaced. }
function FromLauncher(): Boolean;
var
  Tail: String;
begin
  Tail := ' ' + Uppercase(GetCmdTail()) + ' ';
  Result := WizardSilent and (Pos(' /SILENT ', Tail) > 0) and (Pos('/VERYSILENT', Tail) = 0);
end;

{ What the launcher was doing when it found the update: /JOIN= carries the
  link of the server the player pressed Join on. Without it the launcher opens
  the server list. Anything but a prisonmp:// link is dropped. }
function CarryOn(Param: String): String;
var
  Link: String;
begin
  Link := ExpandConstant('{param:JOIN|}');
  if (Pos('prisonmp://', Lowercase(Link)) = 1) and (Pos('"', Link) = 0) then
    Result := '"' + Link + '"'
  else
    Result := '';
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
      Problem := 'Prison Architect is still running. Close the game, then try again.';
    if (Problem <> '') and (SuppressibleMsgBox(Problem, mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY) then
      Abort;
  until Problem = '';
  while Launcher('--uninstall --quiet') <> 0 do
    case SuppressibleMsgBox('PrisonMP could not put the game''s own files back. The reason is in ' +
        ExpandConstant('{localappdata}\PrisonMP\logs\launcher.log') + '.' + #13#10#13#10 +
        'You can ignore this and remove PrisonMP anyway. After that, let Steam verify the game files.',
        mbError, MB_ABORTRETRYIGNORE, IDABORT) of
      IDABORT: Abort;
      IDIGNORE: Exit;
    end;
end;

{ What its owner changed steps out of the uninstaller's way and comes back. }
procedure PutBack();
var
  I: Integer;
begin
  for I := 0 to Aside.Count - 1 do
    RenameFile(Aside[I], ExpandConstant('{app}\') + Changed[I]);
  Aside.Clear;
end;

procedure PutAside();
var
  Known: TStringList;
  Path, Other: String;
  I: Integer;
begin
  Known := NewKnown();
  Aside := TStringList.Create;
  ReadSamples(ExpandConstant('{app}\samples.txt'), Known);
  FindChanged(Known);
  for I := 0 to Changed.Count - 1 do begin
    Path := ExpandConstant('{app}\') + Changed[I];
    Other := GenerateUniqueName(ExtractFileDir(Path), '.yours');
    while not RenameFile(Path, Other) do
      if SuppressibleMsgBox('A file in ' + Path + ' is still open. Close it, then try again.', mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY then begin
        PutBack();
        Abort;
      end;
    Aside.Add(Other);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Restored: Boolean;
begin
  if CurUninstallStep = usUninstall then begin
    PutAside();
    Restored := False;
    try
      RestoreGame();
      Restored := True;
    finally
      if not Restored then
        PutBack();
    end;
  end else if CurUninstallStep = usPostUninstall then begin
    PutBack();
    if FileExists(ExpandConstant('{app}\server.conf')) or (Changed.Count > 0) then
      SuppressibleMsgBox('Your server''s own files are still in ' + ExpandConstant('{app}') +
        ': its settings, prison, logs and what you changed. Delete that folder if you no longer need them.', mbInformation, MB_OK, IDOK);
  end;
end;
