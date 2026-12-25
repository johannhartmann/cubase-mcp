; SPDX-License-Identifier: Apache-2.0
; Compile with scripts/package_windows.ps1 -Compiler (Inno Setup 7).
[Setup]
#ifdef TestBuild
AppId=JohannHartmann.CubaseMCP.Test
VersionInfoDescription=Cubase MCP isolated setup test
#else
AppId=JohannHartmann.CubaseMCP
#endif
AppName=Cubase MCP
AppPublisher=Johann-Peter Hartmann
AppPublisherURL=https://github.com/johannhartmann/cubase-mcp
AppVersion={#Version}
VersionInfoVersion={#Version}.0
; The wizard itself is x64 in both packages: Windows on Arm runs it emulated.
SetupArchitecture=x64
#if Architecture == "arm64"
ArchitecturesAllowed=arm64
#else
ArchitecturesAllowed=x64os
#endif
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
SetupIconFile=icons\Cubase-MCP.ico
UninstallDisplayIcon={uninstallexe}
OutputBaseFilename=CubaseMCP-windows-{#Architecture}-Setup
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
en.Companion=Cubase MCP in the notification area
de.Companion=Cubase MCP im Infobereich
en.Launch=Open Cubase MCP
de.Launch=Cubase MCP öffnen
en.Title=Connect Cubase
de.Title=Cubase verbinden
en.Subtitle=Quit Cubase and Cubase MCP before installing. Only your Windows account will be changed.
de.Subtitle=Bitte Cubase und Cubase MCP vor der Installation beenden. Die Installation gilt nur für dein Benutzerkonto.
en.Details=Setup detects installed Cubase versions. The running host determines which interfaces and functions are available.
de.Details=Setup erkennt installierte Cubase-Versionen. Der laufende Host bestimmt, welche Schnittstellen und Funktionen verfügbar sind.
en.Browse=Choose Cubase folder...
de.Browse=Cubase-Ordner wählen...
en.NotFound=Cubase was not detected. Select the folder containing Cubase.exe.
de.NotFound=Cubase wurde nicht gefunden. Bitte den Ordner mit Cubase.exe auswählen.
en.Clients=Add a local MCP server to installed clients (existing entries stay unchanged)
de.Clients=Lokalen MCP-Server in installierten Clients einrichten (bestehende Einträge bleiben erhalten)
en.Gemini=Gemini Desktop detected. No automatic local MCP configuration is available for this Windows app.
de.Gemini=Gemini Desktop erkannt. Für diese Windows-App ist keine automatische lokale MCP-Einrichtung verfügbar.
en.Skills=Install Cubase skills for Antigravity and Codex (also Claude Code when selected)
de.Skills=Cubase-Skills für Antigravity und Codex installieren (bei Auswahl auch für Claude Code)
en.Restart=Restart connected desktop apps to load their local MCP servers.
de.Restart=Starte die verbundenen Desktop-Apps neu, damit sie ihre lokalen MCP-Server laden.
en.Disconnect=Check these client entries after removal:
de.Disconnect=Bitte diese Client-Einträge nach der Deinstallation prüfen:
en.Access=Local applications can edit projects by default. Existing access settings are preserved.
de.Access=Lokale Programme dürfen standardmäßig Projekte bearbeiten. Vorhandene Zugriffsregeln bleiben erhalten.
en.Observe=Start with read-only access
de.Observe=Mit reinem Lesezugriff starten
en.Finish=Start Cubase and open a project. In the right zone, choose the puzzle icon, Add Extension and Cubase MCP. No mixer insert is needed.%n%nLocal MCP address%nhttp://127.0.0.1:7720/mcp
de.Finish=Starte Cubase und öffne ein Projekt. Wähle in der rechten Zone das Puzzle-Symbol, dann Erweiterung hinzufügen und Cubase MCP. Ein Mixer-Insert ist nicht nötig.%n%nLokale MCP-Adresse%nhttp://127.0.0.1:7720/mcp
en.Warning=Installation succeeded. Check the following client connections.
de.Warning=Die Installation war erfolgreich. Bitte diese Client-Verbindungen prüfen.
en.Error=Could not run the installation helper. Check the setup log.
de.Error=Das Installationsskript konnte nicht ausgeführt werden. Bitte das Setup-Protokoll prüfen.

[Tasks]
Name: "companion"; Description: "{cm:Companion}"
Name: "observe"; Description: "{cm:Observe}"; GroupDescription: "{cm:Access}"; Flags: unchecked; Check: NewPolicy
Name: "chatgpt"; Description: "ChatGPT Desktop / Codex"; GroupDescription: "{cm:Clients}"; Check: HasChatGPT
Name: "desktop"; Description: "Claude Desktop"; GroupDescription: "{cm:Clients}"; Check: HasClaude
Name: "antigravity"; Description: "Google Antigravity Desktop / agy"; GroupDescription: "{cm:Clients}"; Check: HasAntigravity
Name: "codex"; Description: "Codex CLI"; GroupDescription: "{cm:Clients}"; Flags: unchecked
Name: "claude"; Description: "Claude Code"; GroupDescription: "{cm:Clients}"; Flags: unchecked
Name: "skills"; Description: "{cm:Skills}"

[Files]
; Only these scripts belong to Inno. The shared installer owns the runtime
; and VST3 and verifies their hashes before upgrades and removal.
Source: "{#Payload}\install.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "HostDiscovery.cs"; DestDir: "{app}"; Flags: ignoreversion
Source: "windows_wizard.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "windows_clients.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "windows_skills.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\.agents\skills\*"; Excludes: "__pycache__,*.pyc,.*"; DestDir: "{tmp}\skills"; Flags: dontcopy recursesubdirs
Source: "{#Payload}\*"; Excludes: "install.ps1"; DestDir: "{tmp}"; Flags: dontcopy recursesubdirs

#ifndef TestBuild
[Icons]
Name: "{userprograms}\Cubase MCP"; Filename: "{app}\..\runtime\companion\Cubase MCP.exe"; Tasks: companion
[Run]
Filename: "{app}\..\runtime\companion\Cubase MCP.exe"; Description: "{cm:Launch}"; Tasks: companion; Flags: nowait postinstall skipifsilent
#endif

[Code]
var
  Hosts: TOutputMsgWizardPage;
  Browse: TNewButton;
  Root, Report, Apps, AppNotice: String;
  Detected: Boolean;

function HasChatGPT: Boolean;
begin
  Result := Pos('chatgpt' + #13#10, Apps) > 0;
end;

function HasClaude: Boolean;
begin
  Result := Pos('desktop' + #13#10, Apps) > 0;
end;

function HasAntigravity: Boolean;
begin
  Result := Pos('antigravity' + #13#10, Apps) > 0;
end;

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
    Hosts.MsgLabel.Caption := CustomMessage('Details') + #13#10#13#10 + Report + AppNotice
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
  ExtractTemporaryFile('windows_clients.ps1');
  ExtractTemporaryFile('windows_skills.ps1');
  ExtractTemporaryFile('install.ps1');
  ExtractTemporaryFile('HostDiscovery.cs');
  if RunHelper('Clients', ExpandConstant('{tmp}'), '') then begin
    Apps := Report;
    if Pos('gemini' + #13#10, Apps) > 0 then AppNotice := #13#10 + CustomMessage('Gemini');
  end;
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
  if not WizardIsTaskSelected('companion') then Args := Args + ' -NoCompanion';
  if WizardIsTaskSelected('observe') then Args := Args + ' -Observe';
  Clients := '';
  if WizardIsTaskSelected('codex') then Clients := 'codex';
  if WizardIsTaskSelected('chatgpt') then Clients := 'chatgpt';
  if WizardIsTaskSelected('desktop') then Clients := Clients + ',desktop';
  if WizardIsTaskSelected('antigravity') then Clients := Clients + ',antigravity';
  if WizardIsTaskSelected('claude') then Clients := Clients + ',claude-code';
  if WizardIsTaskSelected('skills') then begin
    Clients := Clients + ',skills';
    if WizardIsTaskSelected('claude') then Clients := Clients + ',claude-skills';
  end;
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
    WizardForm.FinishedLabel.Caption := CustomMessage('Finish') + #13#10#13#10 + CustomMessage('Restart');
    WizardForm.FinishedLabel.AdjustHeight;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    if not RunHelper('Uninstall', ExpandConstant('{app}'), '') then begin
      SuppressibleMsgBox(Report, mbError, MB_OK, IDOK);
      Abort;
    end else if Report <> '' then
      SuppressibleMsgBox(CustomMessage('Disconnect') + #13#10 + Report, mbInformation, MB_OK, IDOK);
end;
