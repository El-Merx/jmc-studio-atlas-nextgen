; JMC Studio ATLAS Next-Gen — Windows x64 Installer Script (Inno Setup 6)
; Produces a single definitive Setup.exe installer for Windows 10/11 x64.

#define MyAppName "JMC Studio ATLAS"
#define MyAppVersion "1.0.0-rc1"
#define MyAppPublisher "JMC Studio"
#define MyAppExeName "JMCStudioAtlas.exe"

[Setup]
AppId={{B48C2E11-7A64-4B73-9C4D-91F2E4D12A60}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\JMC Studio\ATLAS NextGen
DefaultGroupName={#MyAppName}
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
DisableProgramGroupPage=yes
LicenseFile=LICENSE_COMPLIANCE.txt
OutputDir=..\dist
OutputBaseFilename=JMCStudioAtlas_Setup_x64
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "..\dist\staging\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "LICENSE_COMPLIANCE.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
