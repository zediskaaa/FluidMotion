#ifndef AppVersion
  #define AppVersion "1.5.1"
#endif

[Setup]
AppId={{6B0B7C52-3B5E-4C43-9C0C-7F2E0D6B5A11}
AppName=FluidMotion
AppVersion={#AppVersion}
AppPublisher=FluidMotion
DefaultDirName={autopf}\FluidMotion
DefaultGroupName=FluidMotion
DisableProgramGroupPage=yes
; Installs for the current user without elevation. The dialog offers an all-users install.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir=..\dist
OutputBaseFilename=FluidMotion-{#AppVersion}-setup
SetupIconFile=..\resources\app.ico
UninstallDisplayIcon={app}\FluidMotion.exe
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[InstallDelete]
; Libraries dropped between versions must not linger.
Type: files; Name: "{app}\*.dll"

[Files]
Source: "..\dist\FluidMotion\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\FluidMotion"; Filename: "{app}\FluidMotion.exe"
Name: "{autodesktop}\FluidMotion"; Filename: "{app}\FluidMotion.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\FluidMotion.exe"; Description: "{cm:LaunchProgram,FluidMotion}"; Flags: nowait postinstall skipifsilent
