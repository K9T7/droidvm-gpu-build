R14.1 x64 aligned probes - diagnostic only; no installation
Active R13 Unified 20.15.3.0 required. Native ARM64 PowerShell 7, non-admin.
Attach QCOW2 as secondary (R141_PROBES), VirtIO GPU active.
Run Test-R14.ps1 -Arch x64 -Test Vulkan first.
This revision corrects the WOW64 UNKNOWN classification using the executable
PE machine; rebuilds only the x64 private Turnip ICD from R12.2's exact Mesa
revision and patches, with matching virtio WDDM UAPI. Historical Zink/clvk and
private loaders remain unchanged. The WDDM transport mismatch is a strong
hypothesis; successful enumeration and GPU commands must be demonstrated.
No system registration, no system DLL or driver changes. x86 deferred.
Logs: TEMP\DroidVM-R141-x64.txt. Backup VM first; diagnostic may hang guest.
