import pathlib,hashlib,json,struct,zipfile,shutil,re
P=pathlib.Path
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def require(ok,msg):
    if not ok:raise RuntimeError(msg)
def machine(data):
    require(data[:2]==b'MZ','invalid MZ')
    off=struct.unpack_from('<I',data,0x3c)[0]
    require(data[off:off+4]==b'PE\0\0','invalid PE')
    return struct.unpack_from('<H',data,off+4)[0]
root=P('R14Probe');root.mkdir()
for arch in ('x64',):(root/arch).mkdir()
for fam,fn,digest in (
    ('opengl','gl.zip','82f487cbbeb379969aacdbafbbb875bb72805fbeec5f7d8cf33c8309e738b1a3'),
    ('opencl','cl.zip','b12f5734897e64ff76771138ca68403dd1fe4d52e75841cb40405fd7214cf592')):
    require(sha(P(fn))==digest,'artifact hash '+fam)
    with zipfile.ZipFile(fn) as z:
        m=json.loads(z.read('flat-runtime.json'));names=z.namelist()
        require(m['schema']==1 and m['family']==fam and m['sources']['parent']=='a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e','source identity')
        require(len(names)==len(set(names)) and set(names)==set(m['files'])|{'flat-runtime.json'},'archive inventory')
        for n,i in m['files'].items():
            require(re.fullmatch('[a-zA-Z0-9_.-]+',n) is not None,'unsafe name')
            require(hashlib.sha256(z.read(n)).hexdigest()==i['sha256'],'file hash '+n)
        if fam=='opengl':require(m['sources']['mesa']=='d69aa548d973d6f0135c2f8222af4e9c4d22ad1b','Mesa source')
        else:require(m['sources']['clvk']=='147b42342ed6cfeb1c41dd3e0db72ae953ad0d27','clvk source')
        for arch,pe in (('x64',0x8664),):
            if fam=='opengl':
                chosen={f'{s}_{arch}.dll' for s in ('viogpu_gl','viogpu_egl','viogpu_gles1','viogpu_gles2','viogpu_gl_vk','viogpu_gl_loader')}|{f'gles-probe-{arch}.exe'}
            else:
                chosen={f'viogpucl_{arch}.dll',f'viogpucl_vk_{arch}.dll'}|{n for n,i in m['files'].items() if i['role']=='compiler'}
                require(m['files']['viogpu_clspv_x64.exe']['sha256']=='79e236af8febd67fd02adfd93f81295c87e868e9fd861f71d03d1057e6be1f9d','compiler hash')
            require(chosen<=set(m['files']),'missing runtime')
            for n in chosen:
                data=z.read(n);expected=0x8664 if m['files'][n]['role']=='compiler' else pe
                require(machine(data)==expected,'wrong PE machine '+n)
                dest=root/arch/n;require(not dest.exists(),'collision '+n);dest.write_bytes(data)
        (root/(fam+'-receipt.json')).write_text(json.dumps(m,indent=2))
for arch,pe in (('x64',0x8664),):
    src=P('compiled')/f'r14-probe-{arch}.exe'
    require(machine(src.read_bytes())==pe,'new probe PE mismatch')
    shutil.copy2(src,root/arch/src.name)
    (root/arch/'private-turnip.json').write_text(json.dumps({'file_format_version':'1.0.0','ICD':{'api_version':'1.4.304','library_path':f'.\\viogpu_gl_vk_{arch}.dll'}},indent=2))
# Replace ONLY the private x64 Vulkan ICD with the pinned R12.2 transport build.
aligned=P('aligned')/'vulkan_freedreno.dll'
data=aligned.read_bytes()
require(machine(data)==0x8664,'aligned ICD must be AMD64')
require(b'A830-R4-SYNC host queue wait failed' in data,'R4 synchronization patch absent')
receipt=json.loads((P('aligned')/'receipt.json').read_text())
require(receipt['mesa']=='1d9ddc7649aa373fe5d6521c6504bf924e6a7aea' and receipt['sha256']==sha(aligned),'aligned build provenance')
shutil.copy2(aligned,root/'x64'/'viogpu_gl_vk_x64.dll')
shutil.copy2(P('aligned')/'receipt.json',root/'aligned-turnip-receipt.json')
manifest=root/'x64'/'private-turnip.json'
manifest.write_text(json.dumps({'file_format_version':'1.0.0','ICD':{'api_version':'1.4.358','library_path':'.\\viogpu_gl_vk_x64.dll'}},indent=2))
for n in ('Test-R14.ps1','README.txt'):shutil.copy2(P('r14-multiarch')/n,root/n)
(root/'manifest.json').write_text(json.dumps({'kind':'r14.1-x64-aligned','files':{p.relative_to(root).as_posix():sha(p) for p in sorted(root.rglob('*')) if p.is_file()}},indent=2))
print('PASS exact source artifacts, SHA256, PE machines and isolated payload')
