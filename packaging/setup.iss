; One .exe: it unpacks packaging/package.py's folder to a temporary place, opens the setup window, and removes it all afterwards.
; iscc /DVersion=0.1.7 /DApp=C:\out\app /DOut=C:\out packaging\setup.iss
[Setup]
AppId=ThreadsOfFatePC
AppName=Threads of Fate PC
AppVersion={#Version}
AppPublisher=Threads of Fate PC contributors
VersionInfoVersion={#Version}
OutputDir={#Out}
OutputBaseFilename=ThreadsOfFatePC-Setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
MinVersion=10.0
; The setup window asks everything, and the game is a plain folder: no pages here, nothing to uninstall.
CreateAppDir=no
Uninstallable=no
DisableReadyPage=yes
DisableFinishedPage=yes

[Messages]
SetupWindowTitle=Threads of Fate PC Setup

[Files]
Source: "{#App}\*"; DestDir: "{tmp}\tof"; Flags: recursesubdirs createallsubdirs ignoreversion

[Run]
Filename: "{tmp}\tof\python\pythonw.exe"; Parameters: "-E -s ""{tmp}\tof\engine\window.py"""; BeforeInstall: HideWizard

[Code]
{ With no other pages Inno Setup still stops at "Ready to Install". Press its button once the window runs (CN_COMMAND, a click for Inno's own buttons). }
procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpReady then
    PostMessage(WizardForm.NextButton.Handle, $BD11, 0, 0);
end;

procedure HideWizard;
begin
  WizardForm.Hide;
end;
