; DroidVM GPU driver - unofficial build installer (Inno Setup 6)
#ifndef OutName
  #define OutName "DroidVM-GPU-Setup"
#endif
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
[Setup]
AppId={{DA7C9AF1-4A6F-4EC4-924A-D1EDC3C09F15}
AppName=DroidVM GPU R15.3 Unified (validation candidate)
AppVersion={#AppVersion}
AppPublisher=anonymix007 / DroidVM team (unofficial build)
DefaultDirName={commonpf}\DroidVM-GPU-R151
DisableDirPage=yes
DisableProgramGroupPage=yes
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
PrivilegesRequired=admin
OutputBaseFilename={#OutName}
OutputDir=.
Compression=lzma2
SolidCompression=yes
AlwaysRestart=no
LicenseFile=LICENSE.txt
InfoBeforeFile=README-install.txt
UninstallDisplayName=DroidVM GPU R15.3 Unified (validation candidate)

[Languages]
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "driver\*"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "probes\*"; DestDir: "{app}\probes"; Flags: ignoreversion
Source: "DroidVM-GPU-Test.cer"; DestDir: "{app}"; Flags: ignoreversion
Source: "Vendor.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "install.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "uninstall.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "README-install.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion

[Code]
var
  DriverExitCode: Integer;
  DriverFailed: Boolean;
function InitializeUninstall(): Boolean;
var
  Code: Integer;
begin
  Code := -1;
  Result := Exec(ExpandConstant('{sysnative}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\uninstall.ps1') + '"',
    ExpandConstant('{app}'), SW_SHOW, ewWaitUntilTerminated, Code) and (Code = 0);
  if not Result then
    MsgBox('Rollback not completed. Keep installation files; switch to SimpleFB and inspect the error.', mbError, MB_OK);
end;
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if FileExists(ExpandConstant('{app}\registration.json')) then
    Result := 'Existing R15.1 driver registration. Keep your working installation; use the diagnostic-only files instead.';
end;
procedure CurStepChanged(CurStep: TSetupStep);
var
  Params: String;
begin
  if CurStep = ssPostInstall then
  begin
    WizardForm.StatusLabel.Caption := 'Verifying certificate and staging unified driver...';
    Params := '-NoProfile -ExecutionPolicy Bypass -File "' +
      ExpandConstant('{app}\install.ps1') + '" -Dir "' + ExpandConstant('{app}') + '"';
    if not Exec(ExpandConstant('{sysnative}\WindowsPowerShell\v1.0\powershell.exe'),
      Params, ExpandConstant('{app}'), SW_SHOW, ewWaitUntilTerminated, DriverExitCode) then
      DriverFailed := True
    else
      DriverFailed := DriverExitCode <> 0;
    if DriverFailed then
      SuppressibleMsgBox('Driver installation failed. Keep SimpleFB. Log: ' +
        ExpandConstant('{commonappdata}\DroidVM-GPU\install.log'), mbCriticalError, MB_OK, IDOK);
  end;
end;
procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpFinished then
  begin
    if DriverFailed then
    begin
      WizardForm.FinishedHeadingLabel.Caption := 'Driver installation failed';
      WizardForm.FinishedLabel.Caption := 'R15.3 not verified. Keep SimpleFB and check C:\ProgramData\DroidVM-GPU\install.log.';
    end
    else
    begin
      WizardForm.FinishedHeadingLabel.Caption := 'R15.3 unified package staged';
      WizardForm.FinishedLabel.Caption := 'Shut down Windows completely. Enable VirtIO GPU in DroidVM and boot. OpenCL registered in both registry views. GPU rendering and desktop OpenGL must be tested separately.';
    end;
  end;
end;
function GetCustomSetupExitCode: Integer;
begin
  if DriverFailed then Result := 10 else Result := 0;
end;
