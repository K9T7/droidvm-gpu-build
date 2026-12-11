import hashlib,json,pathlib,shutil,struct,zipfile,re
P=pathlib.Path
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def require(ok,msg):
    if not ok:raise RuntimeError(msg)
stage=P("stage");stage.mkdir()
base=P("DroidVM-GPU-driver.zip")
require(sha(base)=="e0dc637901d2f3b480f69d9dea769d3b8c1e766037313e4602f715e6037f6b8f","R12.2 source hash mismatch")
with zipfile.ZipFile(base) as z:
    for n in z.namelist():
        require(not n.startswith("/") and ".." not in P(n).parts,"unsafe base path")
    z.extractall(stage)
drv=stage/"driver"
core={p.name:sha(p) for p in drv.iterdir() if p.suffix.lower() in {".dll",".sys"}}
require(set(core)=={"virtio_wddm_rs.sys","dx11um_virtio.dll","dx12um_virtio.dll","droidvm_vulkan.dll","vulkan_freedreno.dll"},"Unexpected R12.2 core files")
manifest=drv/"freedreno_icd.aarch64.json"
vk_hash=sha(manifest)
require(json.loads(manifest.read_text(encoding="utf-8-sig"))["ICD"]["library_path"]==".\\vulkan_freedreno.dll","Unexpected Vulkan manifest")
probes=stage/"probes";probes.mkdir()
all_files={}
for family,archive,digest in [
 ("opengl","gl.zip","82f487cbbeb379969aacdbafbbb875bb72805fbeec5f7d8cf33c8309e738b1a3"),
 ("opencl","cl.zip","b12f5734897e64ff76771138ca68403dd1fe4d52e75841cb40405fd7214cf592")]:
    require(sha(P(archive))==digest,"Wrong artifact "+family)
    with zipfile.ZipFile(archive) as z:
        m=json.loads(z.read("flat-runtime.json"))
        require(m["schema"]==1 and m["family"]==family and m["sources"]["parent"]=="a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e","Wrong artifact identity")
        require(set(z.namelist())==set(m["files"])|{"flat-runtime.json"},"Unexpected artifact inventory")
        if family=="opengl":
            require(m["sources"]["mesa"]=="d69aa548d973d6f0135c2f8222af4e9c4d22ad1b","Wrong Mesa")
            wanted={f"{stem}_arm64.dll" for stem in ("viogpu_gl","viogpu_egl","viogpu_gles1","viogpu_gles2","viogpu_gl_vk","viogpu_gl_loader")}|{"viogpuopengl_arm64.dll"}
            probe_names={"system-probe-arm64.exe","gles-probe-arm64.exe"}
        else:
            require(m["sources"]["clvk"]=="147b42342ed6cfeb1c41dd3e0db72ae953ad0d27","Wrong clvk")
            wanted={"viogpucl_arm64.dll","viogpucl_vk_arm64.dll"}|{n for n,i in m["files"].items() if i["role"]=="compiler"}
            require("viogpu_clspv_x64.exe" in wanted and m["files"]["viogpu_clspv_x64.exe"]["sha256"]=="79e236af8febd67fd02adfd93f81295c87e868e9fd861f71d03d1057e6be1f9d","Wrong compiler")
            probe_names=set()
        require((wanted|probe_names)<=set(m["files"]),"Missing runtime")
        for n,info in m["files"].items():
            require(re.fullmatch(r"[A-Za-z0-9_.-]+",n) is not None,"Unsafe name")
            data=z.read(n);require(hashlib.sha256(data).hexdigest()==info["sha256"],"Hash mismatch "+n)
            if n not in wanted|probe_names:continue
            off=struct.unpack_from("<I",data,0x3c)[0]
            expected=0x8664 if info["role"]=="compiler" else 0xaa64
            require(data[:2]==b"MZ" and data[off:off+4]==b"PE\0\0" and struct.unpack_from("<H",data,off+4)[0]==expected,"Machine mismatch "+n)
            dest=(drv if n in wanted else probes)/n
            require(not dest.exists(),"Collision "+n);dest.write_bytes(data)
            if n in wanted:all_files[n]=sha(dest)
inf=drv/"virtio_wddm_rs.inf"
s=inf.read_text(encoding="utf-8-sig")
require("OpenGLDriverName" not in s and "OpenCLDriverName" not in s,"Existing API registrations unexpected")
s,n=re.subn(r"(?im)^(DriverVer\s*=\s*[^,\r\n]+,\s*)20\.15\.2\.0[ \t]*$",r"\g<1>20.15.3.0",s)
require(n==1,"Base INF version mismatch")
def append(section,lines):
    global s
    pattern=r"(?im)^(\["+re.escape(section)+r"\][ \t]*\n)(.*?)(?=^\[|\Z)"
    matches=list(re.finditer(pattern,s,re.S))
    require(len(matches)==1,"Missing INF section "+section)
    m=matches[0];s=s[:m.end(2)]+("" if s[m.end(2)-1:m.end(2)]=="\n" else "\n")+"\n".join(lines)+"\n\n"+s[m.end(2):]
append("SourceDisksFiles",[f"{n} = 1,," for n in sorted(all_files)])
append("VirtioGpu_Files.Usermode",[f"{n},,,0" for n in sorted(all_files)])
append("VirtioGpu_DeviceSettings",[
    r'HKR,,OpenGLDriverName,0x00010000,"%13%\viogpuopengl_arm64.dll"',
    r'HKR,,OpenGLVersion,0x00010001,1',
    r'HKR,,OpenGLFlags,0x00010001,1'])
require(s.count("VulkanDriverName")==1 and "%13%\\freedreno_icd.aarch64.json" in s,"Vulkan binding changed")
inf.write_bytes(s.replace("\n","\r\n").encode("ascii"))
(drv/"virtio_wddm_rs.cat").unlink()
require(all(sha(drv/n)==d for n,d in core.items()) and sha(manifest)==vk_hash,"Base graphics binaries changed")
P("core-hashes.json").write_text(json.dumps({**core,"freedreno_icd.aarch64.json":vk_hash,**all_files},indent=2))
for n in ["Install-Unified.ps1","Rollback-Unified.ps1","README-install.txt","setup.iss"]:
    shutil.copy2(P("r13-unified")/n,stage/("install.ps1" if n=="Install-Unified.ps1" else "uninstall.ps1" if n=="Rollback-Unified.ps1" else n))
shutil.copy2("r13-unified/Test-Unified.ps1",probes/"Test-Unified.ps1")
shutil.copy2("r13-probes/OpenCLProbe.cs",probes/"OpenCLProbe.cs")
shutil.copy2("LICENSE",stage/"LICENSE.txt")
print("PASS original R12.2 core bytes, Vulkan manifest, native runtime source and exact file hashes")
