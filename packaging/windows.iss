; SPDX-License-Identifier: Apache-2.0
; Compile with scripts/package_windows.ps1 -Compiler (Inno Setup 7).
[Setup]
#ifdef TestBuild
AppId=JohannHartmann.CubaseMCP.Test
VersionInfoDescription=MCP for Cubase isolated setup test
#else
AppId=JohannHartmann.CubaseMCP
#endif
AppName=MCP for Cubase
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

; Generated languages
Name: "fr"; MessagesFile: "compiler:Languages\French.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "it"; MessagesFile: "compiler:Languages\Italian.isl"
Name: "pt"; MessagesFile: "compiler:Languages\Portuguese.isl"
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"
; End generated
[CustomMessages]
en.Companion=MCP for Cubase – Setup and diagnostics
de.Companion=MCP for Cubase – Einrichtung und Diagnose
en.Launch=Open MCP for Cubase
de.Launch=MCP for Cubase öffnen
en.Title=Connect Cubase
de.Title=Cubase verbinden
en.Subtitle=Quit Cubase and MCP for Cubase before installing. Only your Windows account will be changed.
de.Subtitle=Bitte Cubase und MCP for Cubase vor der Installation beenden. Die Installation gilt nur für dein Benutzerkonto.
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
en.Finish=Start Cubase and open a project. In the right zone, choose the puzzle icon, Add Extension and MCP for Cubase. No mixer insert is needed.%n%nLocal MCP address%nhttp://127.0.0.1:7720/mcp
de.Finish=Starte Cubase und öffne ein Projekt. Wähle in der rechten Zone das Puzzle-Symbol, dann Erweiterung hinzufügen und MCP for Cubase. Ein Mixer-Insert ist nicht nötig.%n%nLokale MCP-Adresse%nhttp://127.0.0.1:7720/mcp
en.Warning=Installation succeeded. Check the following client connections.
de.Warning=Die Installation war erfolgreich. Bitte diese Client-Verbindungen prüfen.
en.Error=Could not run the installation helper. Check the setup log.
de.Error=Das Installationsskript konnte nicht ausgeführt werden. Bitte das Setup-Protokoll prüfen.

; Generated languages
fr.Companion=MCP for Cubase – Configuration et diagnostic
fr.Launch=Ouvrir MCP for Cubase
fr.Title=Connecter Cubase
fr.Subtitle=Quittez Cubase et MCP for Cubase avant d'installer. Seul votre compte Windows sera modifié.
fr.Details=La configuration détecte les versions Cubase installées. L'hôte en cours d'exécution détermine quelles interfaces et fonctions sont disponibles.
fr.Browse=Choisissez le dossier Cubase...
fr.NotFound=Cubase n'a pas été détectée. Sélectionnez le dossier contenant Cubase.exe.
fr.Clients=Ajouter un serveur MCP local aux clients installés sans modifier les entrées existantes
fr.Gemini=Gemini Desktop détecté. Aucune configuration MCP locale automatique n'est disponible pour cette application Windows.
fr.Skills=Installer des compétences Cubase pour Antigravity et Codex (également Claude Code lors de la sélection)
fr.Restart=Redémarrer les applications de bureau connectées pour charger leurs serveurs MCP locaux.
fr.Disconnect=Vérifiez ces entrées client après la suppression:
fr.Access=Par défaut, les apps locales peuvent modifier vos projets. Les autorisations existantes sont conservées.
fr.Observe=Commencer en lecture seule
fr.Finish=Commencez Cubase et ouvrez un projet. Dans la zone de droite, choisissez l'icône puzzle, Add Extension et MCP for Cubase. Aucun insert de mixeur n'est nécessaire.%n%nAdresse locale du MCP%nhttp://127.0.0.1:7720/mcp
fr.Warning=L'installation a réussi. Vérifiez les connexions client suivantes.
fr.Error=Impossible d'exécuter l'aide à l'installation. Vérifiez le journal de configuration.
es.Companion=MCP for Cubase – Configuración y diagnóstico
es.Launch=Open MCP for Cubase
es.Title=Conectar Cubase
es.Subtitle=Dejar de Cubase y MCP for Cubase antes de instalar. Sólo tu cuenta de Windows será cambiada.
es.Details=Configuración detecta versiones instaladas en Cubase. El host en ejecución determina qué interfaces y funciones están disponibles.
es.Browse=Elija la carpeta Cubase...
es.NotFound=Cubase no fue detectada. Seleccione la carpeta que contiene Cubase.exe.
es.Clients=Añadir un servidor MCP local a los clientes instalados sin cambiar las entradas existentes
es.Gemini=Gemini Desktop detectado. No hay configuración automática de MCP local disponible para esta aplicación de Windows.
es.Skills=Instala Cubase habilidades para Antigravity y Codex (también Claude Code cuando se selecciona)
es.Restart=reiniciar aplicaciones de escritorio conectadas para cargar sus servidores locales de MCP.
es.Disconnect=Compruebe estas entradas del cliente después de la eliminación:
es.Access=Las apps locales pueden editar proyectos por defecto. Se conservan los permisos existentes.
es.Observe=Iniciar en modo de solo lectura
es.Finish=Iniciar Cubase y abrir un proyecto. En la zona correcta, elija el icono del rompecabezas, Añadir Extension y MCP for Cubase. No es necesario insertar mezclador.%n%nDirección local del MCP%nhttp://127.0.0.1:7720/mcp
es.Warning=La instalación tuvo éxito. Compruebe las siguientes conexiones con el cliente.
es.Error=No pudo ejecutar el ayudante de instalación. Revisa el registro de configuración.
it.Companion=MCP for Cubase – Configurazione e diagnostica
it.Launch=Aprire MCP for Cubase
it.Title=Collegare Cubase
it.Subtitle=Smettere Cubase e MCP for Cubase prima di installare. Solo il tuo account Windows verrà modificato.
it.Details=Setup rileva le versioni Cubase installate. L'host in esecuzione determina quali interfacce e funzioni sono disponibili.
it.Browse=Scegli la cartella Cubase...
it.NotFound=Cubase non è stato rilevato. Selezionare la cartella contenente Cubase.exe.
it.Clients=Aggiungi un server MCP locale ai client installati senza cambiare le voci esistenti
it.Gemini=Rilevato Gemini Desktop. Non è disponibile alcuna configurazione MCP locale automatica per questa applicazione Windows.
it.Skills=Installazione Cubase competenze per Antigravity e Codex (anche) Claude Code quando selezionato)
it.Restart=Riavviare applicazioni desktop connesse per caricare i loro server MCP locali.
it.Disconnect=Controllare queste voci client dopo la rimozione:
it.Access=Le app locali possono modificare i progetti per impostazione predefinita. I permessi esistenti sono mantenuti.
it.Observe=Inizia in sola lettura
it.Finish=Inizia Cubase e apri un progetto. Nella zona giusta, scegliere l'icona puzzle, aggiungere estensione e MCP for Cubase. Non è necessario inserire mixer.%n%nIndirizzo MCP locale%nhttp://127.0.0.1:7720/mcp
it.Warning=L'installazione è riuscita. Controlla le seguenti connessioni client.
it.Error=Non è possibile eseguire l'helper di installazione. Controlla il registro delle impostazioni.
pt.Companion=MCP for Cubase – Configuração e diagnóstico
pt.Launch=Abrir MCP for Cubase
pt.Title=Conectar Cubase
pt.Subtitle=Saia Cubase e MCP for Cubase antes de instalar. Somente sua conta do Windows será alterada.
pt.Details=A configuração detecta versões Cubase instaladas. A máquina em execução determina quais interfaces e funções estão disponíveis.
pt.Browse=Escolha a pasta Cubase...
pt.NotFound=Cubase não foi detectado. Selecione a pasta que contém Cubase.exe.
pt.Clients=Adicionar um servidor MCP local aos clientes instalados sem alterar os registos existentes
pt.Gemini=Ecrã Gemini detectado. Nenhuma configuração MCP local automática está disponível para este aplicativo Windows.
pt.Skills=Instalar Cubase  competências para Antigravity e Codex (também Claude Code  quando seleccionado)
pt.Restart=Reinicie aplicativos de desktop conectados para carregar seus servidores MCP locais.
pt.Disconnect=Verifique estes itens do cliente após a remoção:
pt.Access=Por predefinição, as apps locais podem editar projetos. Mantêm-se as permissões existentes.
pt.Observe=Iniciar em modo só de leitura
pt.Finish=Iniciar Cubase e abrir um projeto. Na zona direita, escolha o ícone do quebra-cabeça, Adicione Extensão e MCP for Cubase. Não é necessária a inserção do misturador.%n%nEndereço MCP local%nhttp://127.0.0.1:7720/mcp
pt.Warning=A instalação foi bem sucedida. Verifique as seguintes conexões com o cliente.
pt.Error=Não foi possível executar o helper de instalação. Verifica o registo de instalação.
ja.Companion=MCP for Cubase – セットアップと診断
ja.Launch=オープニング MCP for Cubase
ja.Title=Cubase を接続する
ja.Subtitle=インストール前にCubaseとMCP for Cubaseを終了します。 Windowsアカウントのみが変更されます。
ja.Details=セットアップは、インストールされたCubaseバージョンを検出します。 実行中のホストは、どのインターフェイスと関数が利用できるかを決定します。
ja.Browse=Cubase フォルダーを選択します。
ja.NotFound=Cubase 検出されませんでした。 含まれているフォルダーを選択します。 Cubase.exe.
ja.Clients=インストール済みクライアントにローカル MCP サーバーを追加（既存の項目は保持）
ja.Gemini=Gemini Desktop 検出される。自動ローカル無し MCP 設定は、このWindowsアプリでご利用いただけます。
ja.Skills=Antigravity と Codex の Cubase のスキルをインストールします。(選択した時にも Claude コード)
ja.Restart=接続されたデスクトップアプリを再起動して、ローカルMCPサーバーをロードします。
ja.Disconnect=削除後のクライアントエントリをチェック:
ja.Access=初期設定ではローカルアプリによる編集が可能です。既存の権限は維持されます。
ja.Observe=読み取り専用で開始
ja.Finish=Cubase を起動し、プロジェクトを開きます。 右側のゾーンで、パズルアイコンを選択し、拡張機能とMCP for Cubaseを追加します。 ミキサーインサートは必要ありません。%n%nローカルMCPアドレス%nhttp://127.0.0.1:7720/mcp
ja.Warning=インストールが成功しました。 以下のクライアントの接続を確認してください。
ja.Error=インストールヘルパーを実行できません。 セットアップログを確認します。
zh.Companion=MCP for Cubase — 设置与诊断
zh.Launch=打开 MCP for Cubase
zh.Title=连接 Cubase
zh.Subtitle=安装前请退出 Cubase 和 MCP for Cubase。仅修改当前 Windows 用户的配置。
zh.Details=安装程序会检测已安装的 Cubase 版本。实际运行的 Cubase 版本决定可用的接口与功能。
zh.Browse=选择 Cubase 文件夹…
zh.NotFound=未检测到 Cubase。请选择包含 Cubase.exe 的文件夹。
zh.Clients=为已安装的客户端添加本地 MCP 服务器（保留现有条目）
zh.Gemini=已检测到 Gemini Desktop。此 Windows 应用暂不支持自动配置本地 MCP。
zh.Skills=为 Antigravity 和 Codex 安装 Cubase Skill（如已选中 Claude Code，也为其安装）
zh.Restart=重新启动已连接的桌面应用，以加载本地 MCP 服务器。
zh.Disconnect=移除后，请检查以下客户端配置：
zh.Access=本地应用默认可以编辑项目。保留现有权限设置。
zh.Observe=以只读方式启动
zh.Finish=启动 Cubase 并打开工程。在右侧区域点击拼图图标，选择“添加扩展”，再选择 MCP for Cubase。无需在混音器中插入效果器。%n%n本地 MCP 地址%nhttp://127.0.0.1:7720/mcp
zh.Warning=安装成功，请检查以下客户端的连接状态。
zh.Error=无法运行安装辅助程序，请检查安装日志。
ru.Companion=MCP for Cubase – Настройка и диагностика
ru.Launch=Открыть MCP for Cubase
ru.Title=Соединить Cubase
ru.Subtitle=Бросить Cubase и MCP for Cubase Перед установкой изменится только ваша учетная запись Windows.
ru.Details=Установка обнаружения установленных Cubase Запуск хоста определяет, какие интерфейсы и функции доступны.
ru.Browse=Выбрать Cubase папка...
ru.NotFound=Cubase не было обнаружено. Выберите папку, содержащую Cubase.exe.
ru.Clients=Добавить локальный сервер MCP в установленные клиенты, сохранив текущие записи
ru.Gemini=Десктоп Gemini обнаружен. Для этого приложения Windows недоступна автоматическая локальная конфигурация MCP.
ru.Skills=Установить Cubase навыки для Antigravity и Codex (также) Claude Code когда выбрано
ru.Restart=Перезагрузите подключенные настольные приложения для загрузки своих локальных серверов MCP.
ru.Disconnect=Проверьте эти записи клиента после удаления:
ru.Access=По умолчанию локальные приложения могут менять проекты. Текущие права сохраняются.
ru.Observe=Начать в режиме чтения
ru.Finish=Запустите Cubase и откройте проект. В правой зоне выберите значок пазла, затем «Добавить расширение» и MCP for Cubase. Вставка в микшер не требуется.%n%nЛокальный адрес MCP%nhttp://127.0.0.1:7720/mcp
ru.Warning=Установка удалась. Проверьте следующие клиентские соединения.
ru.Error=Не удалось запустить установщик. Проверь журнал установки.
; End generated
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
[InstallDelete]
Type: files; Name: "{userprograms}\Cubase MCP.lnk"; Check: IsLegacyCompanionShortcut

[Icons]
Name: "{userprograms}\MCP for Cubase"; Filename: "{app}\..\runtime\companion\Cubase MCP.exe"; Tasks: companion
#endif

[Code]
var
  Hosts: TOutputMsgWizardPage;
  Browse: TNewButton;
  Root, Report, Apps, AppNotice: String;
  Detected: Boolean;

#ifndef TestBuild
function IsLegacyCompanionShortcut: Boolean;
var
  Path: String;
  Shell, Shortcut: Variant;
begin
  Result := False;
  Path := ExpandConstant('{userprograms}\Cubase MCP.lnk');
  if not FileExists(Path) then Exit;
  try
    Shell := CreateOleObject('WScript.Shell');
    Shortcut := Shell.CreateShortcut(Path);
    Result := (Shortcut.Arguments = '') and
      (CompareText(Shortcut.TargetPath, ExpandFileName(ExpandConstant('{app}\..\runtime\companion\Cubase MCP.exe'))) = 0);
  except
    Log('Could not verify the old shortcut. Keeping it.');
  end;
end;
#endif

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
