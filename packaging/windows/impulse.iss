; Compiled only through scripts/package_windows.py, for local and CI releases.
#ifndef PackageDir
  #error PackageDir must name the staged install tree
#endif
#ifndef AppVersion
  #error AppVersion must name the release version
#endif
#ifndef OutputDir
  #error OutputDir must name the release output directory
#endif

[Setup]
AppId={{DDBE22B8-6761-45B0-BE73-D27A2D778580}
AppName=ImPulse
AppVersion={#AppVersion}
AppPublisher=DropGuard
AppPublisherURL=https://github.com/DropGuard/ImPulse
AppSupportURL=https://github.com/DropGuard/ImPulse/issues
DefaultDirName={localappdata}\Programs\ImPulse
DefaultGroupName=ImPulse
DisableProgramGroupPage=auto
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir={#OutputDir}
OutputBaseFilename=ImPulse-{#AppVersion}-windows-x86_64-setup
SetupIconFile=..\..\src\res\icons\common\logo\app\qimgv.ico
UninstallDisplayIcon={app}\bin\impulse.exe
Compression=lzma2/normal
SolidCompression=yes
WizardStyle=modern
LicenseFile={#PackageDir}\licenses\ImPulse-GPL-3.0.txt
ChangesAssociations=no
CloseApplications=yes
RestartApplications=no

[Files]
Source: "{#PackageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Dirs]
; Settings live beside the application on Windows and survive an upgrade/uninstall.
Name: "{app}\bin\conf"; Flags: uninsneveruninstall

[Icons]
Name: "{group}\ImPulse"; Filename: "{app}\bin\impulse.exe"; WorkingDir: "{app}\bin"

[Run]
Filename: "{app}\bin\impulse.exe"; Description: "Launch ImPulse"; Flags: nowait postinstall skipifsilent
