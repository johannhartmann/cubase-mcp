; SPDX-License-Identifier: Apache-2.0
; Compile with scripts/package_windows.ps1 -Compiler (Inno Setup 7).
[Setup]
AppId=JohannHartmann.CubaseMCP
AppName=Cubase MCP
AppPublisher=Johann-Peter Hartmann
AppPublisherURL=https://github.com/johannhartmann/cubase-mcp
AppVersion={#Version}
VersionInfoVersion={#Version}.0
SetupArchitecture=x64
ArchitecturesAllowed=x64os
PrivilegesRequired=lowest
DefaultDirName={%LOCALAPPDATA}\cubase-mcp\setup
DisableDirPage=yes
DisableProgramGroupPage=yes
UsePreviousAppDir=no
UsePreviousTasks=no
AllowCancelDuringInstall=no
CloseApplications=no
RestartApplications=no
WizardStyle=modern
OutputBaseFilename=CubaseMCP-windows-x64-Setup
SetupLogging=yes
Compression=lzma2
#ifdef TestBuild
CreateUninstallRegKey=no
#endif
#ifdef Sign
SignTool=authenticode
SignedUninstaller=yes
#endif

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"

[CustomMessages]
en.Title=Connect Cubase 16
de.Title=Cubase 16 verbinden
en.Subtitle=Close Cubase before installing. Only your Windows account will be changed.
de.Subtitle=Bitte Cubase vor der Installation schließen. Die Installation gilt nur für dein Benutzerkonto.
en.Details=The project plug-in is tested with Cubase Pro 16.0.10.208. Other builds may have limited functionality. Cubase 15 is experimental and will be skipped.
de.Details=Das Projekt-Plug-in wurde mit Cubase Pro 16.0.10.208 getestet. Andere Builds können eingeschränkt sein. Cubase 15 ist experimentell und wird übersprungen.
en.Browse=Choose Cubase folder...
de.Browse=Cubase-Ordner wählen...
en.NotFound=Cubase 16 was not detected. Select the folder containing Cubase 16.exe.
de.NotFound=Cubase 16 wurde nicht gefunden. Bitte den Ordner mit Cubase 16.exe auswählen.
en.Clients=Add a local MCP server to installed clients (existing entries stay unchanged)
de.Clients=Lokalen MCP-Server in installierten Clients einrichten (bestehende Einträge bleiben erhalten)
en.Access=Local applications can edit projects by default. Existing access settings are preserved.
de.Access=Lokale Programme dürfen standardmäßig Projekte bearbeiten. Vorhandene Zugriffsregeln bleiben erhalten.
en.Observe=Start with read-only access
de.Observe=Mit reinem Lesezugriff starten
en.Finish=Start Cubase 16 and open a project. In the right zone, choose the puzzle icon, Add Extension and Cubase MCP. No mixer insert is needed.%n%nLocal MCP address%nhttp://127.0.0.1:7720/mcp
de.Finish=Starte Cubase 16 und öffne ein Projekt. Wähle in der rechten Zone das Puzzle-Symbol, dann Erweiterung hinzufügen und Cubase MCP. Ein Mixer-Insert ist nicht nötig.%n%nLokale MCP-Adresse%nhttp://127.0.0.1:7720/mcp
en.Warning=Installation succeeded. Check the following client connections.
de.Warning=Die Installation war erfolgreich. Bitte diese Client-Verbindungen prüfen.
en.Error=Could not run the installation helper. Check the setup log.
de.Error=Das Installationsskript konnte nicht ausgeführt werden. Bitte das Setup-Protokoll prüfen.

[Tasks]
Name: "observe"; Description: "{cm:Observe}"; GroupDescription: "{cm:Access}"; Flags: unchecked; Check: NewPolicy
Name: "codex"; Description: "Codex CLI"; GroupDescription: "{cm:Clients}"; Flags: unchecked
Name: "claude"; Description: "Claude Code"; GroupDescription: "{cm:Clients}"; Flags: unchecked

[Files]
; Only these two scripts belong to Inno. The shared installer owns the runtime
; and VST3 and verifies their hashes before upgrades and removal.
Source: "{#Payload}\install.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "windows_wizard.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Payload}\*"; Excludes: "install.ps1"; DestDir: "{tmp}"; Flags: dontcopy recursesubdirs

[Code]
var
  Hosts: TOutputMsgWizardPage;
  Browse: TNewButton;
  Root, Report: String;
  Detected: Boolean;

function NewPolicy: Boolean;
begin
  Result := not FileExists(ExpandConstant('{%LOCALAPPDATA}\cubase-mcp\access.json'));
end;

function RunHelper(Action, Folder, Options: String): Boolean;
var
  Code, I: Integer;
  Lines: TArrayOfString;
  FileName, Args: String;
begin
  FileName := ExpandConstant('{tmp}\result.txt');
  DeleteFile(FileName);
  Report := '';
  Args := '-NoLogo -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File "' +
          Folder + '\windows_wizard.ps1" -Report "' + FileName + '" -Action ' + Action + Options;
  Result := Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
                 Args, Folder, SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0);
  if LoadStringsFromFile(FileName, Lines) then
    for I := 0 to GetArrayLength(Lines) - 1 do
      Report := Report + Lines[I] + #13#10;
  if (not Result) and (Report = '') then Report := CustomMessage('Error');
  Log(Action + ' (' + IntToStr(Code) + ') ' + Report);
end;

function RootOption: String;
begin
  Result := '';
  if Root <> '' then Result := ' -CubaseRoot "' + Root + '\."';
end;

procedure Detect;
begin
  Detected := RunHelper('Detect', ExpandConstant('{tmp}'), RootOption);
  if Detected then
    Hosts.MsgLabel.Caption := CustomMessage('Details') + #13#10#13#10 + Report
  else
    Hosts.MsgLabel.Caption := CustomMessage('NotFound') + #13#10#13#10 + Report;
end;

procedure SelectRoot(Sender: TObject);
var
  Path: String;
begin
  Path := Root;
  if BrowseForFolder(CustomMessage('Browse'), Path, False) then begin
    Root := Path;
    Detect;
  end;
end;

procedure InitializeWizard;
begin
  ExtractTemporaryFile('windows_wizard.ps1');
  ExtractTemporaryFile('install.ps1');
  Hosts := CreateOutputMsgPage(wpWelcome, CustomMessage('Title'), CustomMessage('Subtitle'), '');
  Browse := TNewButton.Create(Hosts);
  Browse.Parent := Hosts.Surface;
  Browse.Caption := CustomMessage('Browse');
  Browse.Width := ScaleX(192);
  Browse.Height := WizardForm.NextButton.Height;
  Browse.Top := Hosts.SurfaceHeight - Browse.Height - ScaleY(4);
  Hosts.MsgLabel.AutoSize := False;
  Hosts.MsgLabel.WordWrap := True;
  Hosts.MsgLabel.Height := Browse.Top - ScaleY(8);
  Browse.OnClick := @SelectRoot;
  Root := ExpandConstant('{param:CUBASEROOT|}');
  if Pos('"', Root) <> 0 then Abort;
  Detect;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = Hosts.ID) and not Detected then begin
    SuppressibleMsgBox(Hosts.MsgLabel.Caption, mbError, MB_OK, IDOK);
    Result := False;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not Detected then Result := Report
  else if CompareText(ExpandConstant('{app}'), ExpandConstant('{%LOCALAPPDATA}\cubase-mcp\setup')) <> 0 then
    Result := CustomMessage('Error');
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Args, Clients: String;
begin
  if CurStep <> ssInstall then Exit;
  ExtractTemporaryFiles('{tmp}\*');
  Args := RootOption;
  if WizardIsTaskSelected('observe') then Args := Args + ' -Observe';
  Clients := '';
  if WizardIsTaskSelected('codex') then Clients := 'codex';
  if WizardIsTaskSelected('claude') then Clients := Clients + ',claude-code';
  if Clients <> '' then Args := Args + ' -Clients "' + Clients + '"';
  if not RunHelper('Install', ExpandConstant('{tmp}'), Args) then begin
    SuppressibleMsgBox(Report, mbError, MB_OK, IDOK);
    Abort;
  end;
  if Report <> '' then
    SuppressibleMsgBox(CustomMessage('Warning') + #13#10 + Report, mbInformation, MB_OK, IDOK);
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpFinished then begin
    WizardForm.FinishedLabel.Caption := CustomMessage('Finish');
    WizardForm.FinishedLabel.AdjustHeight;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    if not RunHelper('Uninstall', ExpandConstant('{app}'), '') then begin
      SuppressibleMsgBox(Report, mbError, MB_OK, IDOK);
      Abort;
    end;
end;
