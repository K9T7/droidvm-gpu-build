#!/usr/bin/env python3
"""Package isolated probes, not an installable GPU driver."""
import hashlib, json, pathlib, shutil, struct, zipfile
P=pathlib.Path
ROOT=P("candidate")
ROOT.mkdir(exist_ok=False)
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def check(ok,msg):
    if not ok: raise RuntimeError(msg)
def machine(p):
    b=p.read_bytes()
    check(b[:2]==b"MZ",f"Invalid MZ: {p}")
    n=struct.unpack_from("<I",b,0x3c)[0]
    check(b[n:n+4]==b"PE\0\0",f"Invalid PE: {p}")
    return struct.unpack_from("<H",b,n+4)[0]
source_parent="a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e"
sources={
  "opengl":("gl.zip","82f487cbbeb379969aacdbafbbb875bb72805fbeec5f7d8cf33c8309e738b1a3"),
  "opencl":("cl.zip","b12f5734897e64ff76771138ca68403dd1fe4d52e75841cb40405fd7214cf592")
}
for family,(zipname,digest) in sources.items():
    check(sha(P(zipname))==digest,f"Exact artifact digest mismatch: {family}")
    out=ROOT/family;out.mkdir()
    with zipfile.ZipFile(zipname) as z:
        names=z.namelist()
        check(len(names)==len(set(names)) and all(P(n).name==n and "\\" not in n for n in names),f"Unexpected archive layout: {family}")
        m=json.loads(z.read("flat-runtime.json"))
        check(m["schema"]==1 and m["family"]==family and m["sources"]["parent"]==source_parent,f"Wrong artifact identity: {family}")
        check(set(names)==set(m["files"])|{"flat-runtime.json"},f"Unexpected files: {family}")
        if family=="opengl":
            check(m["sources"]["mesa"]=="d69aa548d973d6f0135c2f8222af4e9c4d22ad1b" and m["sources"]["mesa_run"]==47586382696,"Wrong Mesa source")
            chosen={f"{stem}_arm64.dll" for stem in ("viogpu_gl","viogpu_egl","viogpu_gles1","viogpu_gles2","viogpu_gl_vk","viogpu_gl_loader")}|{"gles-probe-arm64.exe"}
        else:
            check(m["sources"]["clvk"]=="147b42342ed6cfeb1c41dd3e0db72ae953ad0d27" and m["sources"]["clvk_runtime_ci"]==34742607712,"Wrong clvk source")
            chosen={"viogpucl_arm64.dll","viogpucl_vk_arm64.dll","windows-flat-check-arm64.exe"}|{n for n,i in m["files"].items() if i["role"]=="compiler"}
            check("viogpu_clspv_x64.exe" in chosen,"Missing compiler")
            check(m["files"]["viogpu_clspv_x64.exe"]["sha256"]=="79e236af8febd67fd02adfd93f81295c87e868e9fd861f71d03d1057e6be1f9d","Compiler mismatch")
        check(chosen<=set(m["files"]),f"Missing payload: {family}")
        for n,info in m["files"].items():
            data=z.read(n)
            check(hashlib.sha256(data).hexdigest()==info["sha256"],f"Hash mismatch: {n}")
            if n not in chosen: continue
            p=out/n;p.write_bytes(data)
            expected=0x8664 if info["role"]=="compiler" else 0xaa64
            check(machine(p)==expected,f"PE machine mismatch: {n}")
        (out/"upstream-receipt.json").write_text(json.dumps(m,indent=2)+"\n")
        if family=="opengl":
            (out/"native-turnip.json").write_text(json.dumps({"file_format_version":"1.0.0","ICD":{"api_version":"1.4.304","library_path":".\\viogpu_gl_vk_arm64.dll"}},indent=2)+"\n")
for n in ("OpenCLProbe.cs","Test-R13.ps1","README.md"):
    shutil.copy2(P("r13-probes")/n,ROOT/n)
manifest={"schema":1,"kind":"isolated-test-only","files":{p.relative_to(ROOT).as_posix():sha(p) for p in sorted(ROOT.rglob("*")) if p.is_file()}}
(ROOT/"manifest.json").write_text(json.dumps(manifest,indent=2)+"\n")
with zipfile.ZipFile("DroidVM-R13-API-Probes.zip","w",zipfile.ZIP_DEFLATED,compresslevel=5) as z:
    for p in sorted(ROOT.rglob("*")):
        if p.is_file(): z.write(p,p.relative_to(ROOT))
P("SHA256SUMS.txt").write_text(sha(P("DroidVM-R13-API-Probes.zip"))+"  DroidVM-R13-API-Probes.zip\n")
print("PASS exact upstream artifact hashes, source receipts, all file hashes and selected PE machines")
