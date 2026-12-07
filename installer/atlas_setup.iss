; JMC Studio ATLAS NEXTGEN — Windows x64 Commercial Installer Script (Inno Setup 6)
; Produces the single definitive installer: JMCStudioAtlas_NEXTGEN_Setup_x64.exe

#define MyAppName "JMC Studio ATLAS NEXTGEN"
#define MyAppVersion "1.0.0"
#define MyAppPublisher "JMC Studio"
#define MyAppExeName "JMCStudioAtlas.exe"
#define MyAppAssocName "Proyecto JMC Studio ATLAS"
#define MyAppAssocExt ".atlasproj"
#define MyAppAssocKey "JMCStudioAtlas.Project"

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
ChangesAssociations=yes
LicenseFile=LICENSE_COMPLIANCE.txt
OutputDir=..\dist
OutputBaseFilename=JMCStudioAtlas_NEXTGEN_Setup_x64
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "associate"; Description: "Asociar archivos {#MyAppAssocExt} con {#MyAppName}"; GroupDescription: "Asociaciones de archivo:"

[Files]
Source: "..\dist\staging\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "LICENSE_COMPLIANCE.txt"; DestDir: "{app}"; Flags: ignoreversion

[Registry]
Root: HKA; Subkey: "Software\Classes\{#MyAppAssocExt}\OpenWithProgids"; ValueType: string; ValueName: "{#MyAppAssocKey}"; ValueData: ""; Flags: uninsdeletevalue; Tasks: associate
Root: HKA; Subkey: "Software\Classes\{#MyAppAssocKey}"; ValueType: string; ValueName: ""; ValueData: "{#MyAppAssocName}"; Flags: uninsdeletekey; Tasks: associate
Root: HKA; Subkey: "Software\Classes\{#MyAppAssocKey}\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#MyAppExeName},0"; Tasks: associate
Root: HKA; Subkey: "Software\Classes\{#MyAppAssocKey}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExeName}"" ""%1"""; Tasks: associate

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
