import hashlib,json,pathlib,shutil,zipfile
P=pathlib.Path
root=P("payload/R13OpenCL");root.mkdir(parents=True)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
assert sha(P("artifact.zip"))=="7702dc5c92dd4c83031b2a97482aa8bc287979282c0231b6ffb744c58825d37c"
with zipfile.ZipFile("artifact.zip") as z:
    assert set(z.namelist())=={"DroidVM-R13-API-Probes.zip","SHA256SUMS.txt"}
    z.extractall("bundle")
p=P("bundle/DroidVM-R13-API-Probes.zip")
assert sha(p)==P("bundle/SHA256SUMS.txt").read_text().split()[0]
with zipfile.ZipFile(p) as z:
    m=json.loads(z.read("manifest.json"))
    assert m["kind"]=="isolated-test-only"
    for n,d in m["files"].items():
        assert hashlib.sha256(z.read(n)).hexdigest()==d,n
        if n=="OpenCLProbe.cs" or n.startswith("opencl/"):
            assert ".." not in P(n).parts and "\\" not in n
            dst=root/n;dst.parent.mkdir(exist_ok=True,parents=True);dst.write_bytes(z.read(n))
assert (root/"opencl/viogpucl_arm64.dll").is_file()
assert (root/"opencl/viogpu_clspv_x64.exe").is_file()
# Do not install executables used only for preflight or the old manifest.
(root/"opencl/windows-flat-check-arm64.exe").unlink()
(root/"opencl/upstream-receipt.json").unlink()
for n in ["Install-OpenCL.ps1","Test-OpenCL.ps1","README.txt"]:
    shutil.copy2(P("r13.1")/n,root/n)
files={p.relative_to(root).as_posix():sha(p) for p in root.rglob("*") if p.is_file() and p.name not in ("Install-OpenCL.ps1","README.txt")}
(root/"manifest.json").write_text(json.dumps({"kind":"r13.1-native-opencl","files":files},indent=2)+"\n")
print("Verified exact device-tested runtime and generated installation manifest")
