; DroidVM GPU driver - unofficial build installer (Inno Setup 6)
#ifndef OutName
  #define OutName "DroidVM-GPU-Setup"
#endif
#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
[Setup]
AppId={{6B0D1E52-4C1B-4E0A-9C3D-D401D0D0A829}
AppName=DroidVM GPU driver (unofficial build)
AppVersion={#AppVersion}
AppPublisher=anonymix007 / DroidVM team (unofficial build)
DefaultDirName={commonpf}\DroidVM-GPU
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
UninstallDisplayName=DroidVM GPU driver (unofficial build)

[Languages]
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "driver\*"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "DroidVM-GPU-Test.cer"; DestDir: "{app}"; Flags: ignoreversion
Source: "install.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "uninstall.ps1"; DestDir: "{app}"; Flags: ignoreversion
Source: "README-install.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion

[UninstallRun]
Filename: "{sysnative}\WindowsPowerShell\v1.0\powershell.exe"; \
  Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\uninstall.ps1"""; \
  Flags: runhidden waituntilterminated; RunOnceId: "RemoveDriver"

[Code]
var
  DriverExitCode: Integer;
  DriverFailed: Boolean;
procedure CurStepChanged(CurStep: TSetupStep);
var
  Params: String;
begin
  if CurStep = ssPostInstall then
  begin
    WizardForm.StatusLabel.Caption := 'Verifying certificate and staging R12 driver...';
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
      WizardForm.FinishedLabel.Caption := 'R12 not verified. Keep SimpleFB and check C:\ProgramData\DroidVM-GPU\install.log.';
    end
    else
    begin
      WizardForm.FinishedHeadingLabel.Caption := 'R12 driver package verified';
      WizardForm.FinishedLabel.Caption := 'Shut down Windows completely. Enable VirtIO GPU in DroidVM and boot. GPU rendering must be tested separately.';
    end;
  end;
end;
function GetCustomSetupExitCode: Integer;
begin
  if DriverFailed then Result := 10 else Result := 0;
end;
