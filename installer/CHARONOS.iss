; ---------------------------------------------------------------------------
;  CHARONOS 0.0.1 - Windows x64 installer (Inno Setup 6)
;
;  Build it with scripts\package.ps1, or manually:
;     ISCC.exe /DPackageDir=<staged app dir> /DVersion=0.0.1 ^
;            /DOutputDir=<dist dir> installer\CHARONOS.iss
;
;  The installer is intentionally NOT code-signed. Windows SmartScreen will
;  show an "unknown publisher" warning; see dist\SHA256SUMS.txt to verify the
;  download instead.
; ---------------------------------------------------------------------------

#ifndef PackageDir
  #error PackageDir must point to the staged application folder
#endif
#ifndef Version
  #define Version "0.0.1"
#endif
#ifndef OutputDir
  #define OutputDir "dist"
#endif

#define AppName "CHARONOS"
#define AppNameFull "CHARONOS"
#define ExeName "CHARONOS.exe"
#define AppId "{{5E486E6A-1B70-4D2C-AB48-37E9F80838B5}"
#define AppPublisher "CHARONOS contributors"
#define AppURL "https://github.com/Baek121088/CHARONOS"

[Setup]
AppId={#AppId}
AppName={#AppNameFull}
AppVersion={#Version}
AppVerName={#AppNameFull} {#Version}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppURL}
AppSupportURL={#AppURL}/issues
AppUpdatesURL={#AppURL}/releases
VersionInfoVersion={#Version}
VersionInfoProductVersion={#Version}
DefaultDirName={autopf}\CHARONOS
DefaultGroupName=CHARONOS
DisableProgramGroupPage=yes
DisableDirPage=no
DisableWelcomePage=no
DisableReadyPage=no
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
SetupIconFile=..\res\app.ico
UninstallDisplayIcon={app}\{#ExeName}
UninstallDisplayName={#AppNameFull}
OutputDir={#OutputDir}
OutputBaseFilename=CHARONOS-Setup-x64
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes
RestartApplications=no
ChangesAssociations=yes
AllowNoIcons=yes
MissingRunOnceIdsWarning=no
SetupLogging=yes
; The build is unsigned: no code-signing certificate is purchased, configured or used.
SignedUninstaller=no
MinVersion=10.0.19041

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "korean"; MessagesFile: "compiler:Languages\Korean.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "associate"; Description: "{cm:AssocFileExtension,CHARONOS,.frvm}"; Flags: unchecked

[Files]
Source: "{#PackageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; Documentation that is nice to have next to the program.
Source: "{#PackageDir}\docs\*"; DestDir: "{app}\docs"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "{#PackageDir}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

[InstallDelete]
; Remove known-obsolete program files from the pre-CHARONOS (MiruPlayer) era and the old
; MCP bridge name. These are specific files, never the whole directory, and never user data
; (settings live in the registry, projects/media elsewhere). General obsolete files (old
; versioned DLLs, etc.) are removed after install by the manifest cleanup in [Code]. Portable
; installs keep their settings and user files next to the exe; those are explicitly excluded there.
Type: files; Name: "{app}\MiruPlayer.exe"
Type: files; Name: "{app}\MiruPlayer-Lite.exe"
Type: files; Name: "{app}\miru-mcp.exe"
Type: files; Name: "{app}\miru_mcp.exe"

[Icons]
Name: "{group}\CHARONOS"; Filename: "{app}\{#ExeName}"; WorkingDir: "{app}"; AppUserModelID: CHARONOS
Name: "{group}\CHARONOS User Guide"; Filename: "{app}\docs\USER-GUIDE.html"; WorkingDir: "{app}"; Tasks: 
Name: "{group}\CHARONOS Licenses"; Filename: "{app}\licenses"; WorkingDir: "{app}"
Name: "{group}\{cm:UninstallProgram,CHARONOS}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\CHARONOS"; Filename: "{app}\{#ExeName}"; WorkingDir: "{app}"; Tasks: desktopicon

[Registry]
; Optional .frvm association (per machine, because the installer runs elevated).
Root: HKLM; Subkey: "Software\Classes\.frvm\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Project"; ValueData: ""; Flags: uninsdeletevalue; Tasks: associate
Root: HKLM; Subkey: "Software\Classes\CHARONOS.Project"; ValueType: string; ValueName: ""; ValueData: "CHARONOS Project"; Flags: uninsdeletekey; Tasks: associate
Root: HKLM; Subkey: "Software\Classes\CHARONOS.Project\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"",0"; Flags: uninsdeletekey; Tasks: associate
Root: HKLM; Subkey: "Software\Classes\CHARONOS.Project\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""; Flags: uninsdeletekey; Tasks: associate
Root: HKLM; Subkey: "Software\Classes\.frvm"; ValueType: string; ValueName: ""; ValueData: "CHARONOS.Project"; Flags: uninsdeletevalue; Tasks: associate

; Register CHARONOS in Windows Explorer "Open with" for video files (non-intrusive; never overrides default player).
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "CHARONOS"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "CHARONOS"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\CHARONOS.Video"; ValueType: string; ValueName: ""; ValueData: "CHARONOS Video"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\CHARONOS.Video\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"",0"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\CHARONOS.Video\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".mp4"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".mov"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".mkv"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".avi"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".webm"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".m4v"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".wmv"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".flv"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".mpg"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".mpeg"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".mxf"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.mp4\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.mov\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.mkv\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.avi\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.webm\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.m4v\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.wmv\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.flv\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.mpg\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.mpeg\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.mxf\OpenWithProgids"; ValueType: string; ValueName: "CHARONOS.Video"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "CHARONOS"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "Frame-accurate video reference review and annotation tool for animators."; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities\FileAssociations"; ValueType: string; ValueName: ".frvm"; ValueData: "CHARONOS.Project"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities\FileAssociations"; ValueType: string; ValueName: ".mp4"; ValueData: "CHARONOS.Video"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities\FileAssociations"; ValueType: string; ValueName: ".mov"; ValueData: "CHARONOS.Video"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities\FileAssociations"; ValueType: string; ValueName: ".mkv"; ValueData: "CHARONOS.Video"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities\FileAssociations"; ValueType: string; ValueName: ".avi"; ValueData: "CHARONOS.Video"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\CHARONOS\Capabilities\FileAssociations"; ValueType: string; ValueName: ".webm"; ValueData: "CHARONOS.Video"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "CHARONOS"; ValueData: "Software\CHARONOS\Capabilities"; Flags: uninsdeletevalue

[Run]
Filename: "{app}\{#ExeName}"; Description: "{cm:LaunchProgram,CHARONOS}"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Never delete anything outside the installation directory: projects, media and settings
; live elsewhere and are preserved on purpose.
Type: files; Name: "{app}\installed-files.txt"

[Code]
const
  ATTR_DIRECTORY = $10;
  CHARONOS_REPARSE_ATTR = $400;

// Only relative paths inside {app} may appear in the install manifest. Anything else is ignored
// so a tampered manifest can never make the cleanup step treat a path as "already known".
function IsSafeRelativePath(S: String): Boolean;
var
  i: Integer;
begin
  Result := False;
  if (S = '') or (Length(S) > 1024) then Exit;
  if Pos('..', S) > 0 then Exit;
  if (S[1] = '/') or (S[1] = '\') or (Pos(':', S) > 0) then Exit;
  for i := 1 to Length(S) do
    if (S[i] < #32) or (S[i] = #127) then Exit;
  Result := True;
end;

// Portable installs keep settings (and often projects/downloads) next to the executable. They
// are user data, never part of the shipped manifest, so the obsolete-file cleanup must not touch
// them.
function IsUserDataPath(Rel: String): Boolean;
var
  Lower: String;
begin
  Lower := Lowercase(Rel);
  Result := (Lower = 'portable.ini') or (Lower = 'settings') or (Pos('settings/', Lower) = 1) or
            (Lower = 'projects') or (Pos('projects/', Lower) = 1) or
            (Lower = 'downloads') or (Pos('downloads/', Lower) = 1);
end;

procedure RemoveOrphanedFilesInDir(Dir, RelDir: String; var Keep: TArrayOfString); forward;

procedure RemoveOrphanedFilesInDir(Dir, RelDir: String; var Keep: TArrayOfString);
var
  Rec: TFindRec;
  Res: Boolean;
  Child, Rel, NameLower: String;
  idx: Integer;
  Found: Boolean;
begin
  Res := FindFirst(Dir + '\*', Rec);
  try
    while Res do
    begin
      if (Rec.Name <> '.') and (Rec.Name <> '..') then
      begin
        Child := Dir + '\' + Rec.Name;
        if RelDir = '' then Rel := Rec.Name else Rel := RelDir + '/' + Rec.Name;
        // Never delete portable settings or user projects/downloads during an upgrade.
        if not IsUserDataPath(Rel) then
        begin
          // Never follow junctions, directory symlinks or other reparse points. The installer runs
          // elevated, so a junction planted in {app} could otherwise redirect deletions outside it.
          if (Rec.Attributes and CHARONOS_REPARSE_ATTR) = 0 then
          begin
            if (Rec.Attributes and ATTR_DIRECTORY) <> 0 then
              RemoveOrphanedFilesInDir(Child, Rel, Keep)
            else
            begin
              NameLower := Lowercase(Rec.Name);
              Found := False;
              for idx := 0 to High(Keep) do
                if Keep[idx] = Lowercase(Rel) then begin Found := True; Break; end;
              // Keep the manifest itself and Inno's own uninstaller (unins000.*); remove only
              // files that are not part of this install (obsolete files from the previous one).
              if (not Found) and (NameLower <> 'installed-files.txt') and (Pos('unins', NameLower) <> 1) then
                DeleteFile(Child);
            end;
          end;
        end;
      end;
      Res := FindNext(Rec);
    end;
  finally
    FindClose(Rec);
  end;
end;

procedure RemoveObsoleteFiles;
var
  Root, ManifestPath: String;
  Data: AnsiString;
  S: String;
  Keep: TArrayOfString;
  i, n: Integer;
  line: String;
begin
  Root := ExpandConstant('{app}');
  ManifestPath := Root + '\installed-files.txt';
  if not FileExists(ManifestPath) then Exit;   // very old install: nothing to compare against
  if not LoadStringFromFile(ManifestPath, Data) then Exit;
  if Length(Data) > 4 * 1024 * 1024 then Exit; // implausible manifest: do not clean up
  S := String(Data);
  SetArrayLength(Keep, 0);
  i := 1;
  n := Length(S);
  while i <= n do
  begin
    line := '';
    while (i <= n) and (S[i] <> #10) and (S[i] <> #13) do
    begin
      line := line + S[i];
      Inc(i);
    end;
    while (i <= n) and ((S[i] = #10) or (S[i] = #13)) do Inc(i);
    line := Trim(line);
    if line <> '' then
    begin
      if not IsSafeRelativePath(line) then Exit;  // tampered manifest: abort cleanup entirely
      SetArrayLength(Keep, Length(Keep) + 1);
      Keep[High(Keep)] := Lowercase(line);
    end;
  end;
  if GetArrayLength(Keep) = 0 then Exit;  // an empty manifest must never delete anything
  RemoveOrphanedFilesInDir(Root, '', Keep);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  // The new files, icons and registry are already in place (new version fully functional);
  // only now drop files left over from the previous version that CHARONOS no longer ships.
  if CurStep = ssPostInstall then
    RemoveObsoleteFiles;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
  begin
    if not UninstallSilent then
    begin
      if MsgBox('Delete CHARONOS settings as well?' + #13#10 +
                'Your projects, media and bookmarks are never touched by uninstalling.' + #13#10 +
                'Choose No to keep your preferences for a future install.',
                mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
        RegDeleteKeyIncludingSubkeys(HKCU, 'Software\CHARONOS');
    end;
  end;
end;