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
def extract_exact(fn,digest,out):
    require(sha(P(fn))==digest,'archive SHA256 mismatch '+fn)
    with zipfile.ZipFile(fn) as z:
        require(len(z.namelist())==len(set(z.namelist())),'duplicate entries')
        for n in z.namelist():
            require(not n.startswith('/') and '\\' not in n and '..' not in P(n).parts and ':' not in n,'unsafe archive path')
        z.extractall(out)
stage=P('stage');stage.mkdir()
extract_exact('r13.zip','06eb2fd246de3e6d1e06ab1403481aac33280ea3dd5af590a2545514f188b92a',stage)
extract_exact('r141.zip','f7a5926513cf41870def1beb7c8a4b1f4fcba2faf27323fb14e1e3e026f88ae9',P('r141'))
drv=stage/'driver';probes=stage/'probes'
r=P('r141/R14Probe');m=json.loads((r/'manifest.json').read_text())
require(m['kind']=='r14.1-x64-aligned','wrong validated probe archive')
for n,d in m['files'].items():require(sha(r/n)==d,'probe file mismatch '+n)
core={p.name:sha(p) for p in drv.iterdir() if p.suffix.lower() in ('.sys','.dll','.exe','.json')}
require({'virtio_wddm_rs.sys','dx11um_virtio.dll','dx12um_virtio.dll','vulkan_freedreno.dll','droidvm_vulkan.dll','freedreno_icd.aarch64.json'}<=set(core),'native core missing')
new=[]
for p in sorted((r/'x64').glob('*.dll')):
    require(machine(p.read_bytes())==0x8664,'not x64 '+p.name)
    dest=drv/p.name
    if dest.exists():
        require(sha(dest)==sha(p),'shared compiler dependency mismatch '+p.name)
    else:
        shutil.copy2(p,dest);new.append(p.name)
for p in (r/'x64').glob('*.exe'):
    if p.name=='r14-probe-x64.exe':continue
    if p.name=='gles-probe-x64.exe':shutil.copy2(p,probes/p.name);continue
    require(machine(p.read_bytes())==0x8664,'not x64 '+p.name)
    dest=drv/p.name
    if dest.exists():require(sha(dest)==sha(p),'compiler mismatch')
    else:shutil.copy2(p,dest);new.append(p.name)
# Hybrid adapters from the exact historical signed-off ABI artifacts; no public
# Windows loaders are distributed or replaced. Their device operation is untested.
for family,fn,digest,names in (
 ('opengl','gl.zip','82f487cbbeb379969aacdbafbbb875bb72805fbeec5f7d8cf33c8309e738b1a3',('viogpuopengl.dll','system-probe-x64.exe')),
 ('opencl','cl.zip','b12f5734897e64ff76771138ca68403dd1fe4d52e75841cb40405fd7214cf592',('viogpucl.dll',))):
    require(sha(P(fn))==digest,'artifact mismatch')
    with zipfile.ZipFile(fn) as z:
        a=json.loads(z.read('flat-runtime.json'))
        require(a['family']==family and a['sources']['parent']=='a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e','artifact source mismatch')
        for n in names:
            data=z.read(n);i=a['files'][n]
            require(hashlib.sha256(data).hexdigest()==i['sha256'],'proxy hash mismatch')
            if n.endswith('.exe'):
                require(machine(data)==0x8664,'system probe architecture')
                (probes/n).write_bytes(data)
            else:
                require(i['machine']=='arm64x' and machine(data)==0xaa64,'expected ARM64X proxy')
                (drv/n).write_bytes(data);new.append(n)
# The hybrid Vulkan proxy expects per-architecture sibling names. Keep the
# installed R13 core untouched; use its exact bytes also under the native alias.
shutil.copy2(drv/'vulkan_freedreno.dll',drv/'viogpu_gl_vk_arm64.dll')
core['viogpu_gl_vk_arm64.dll']=core['vulkan_freedreno.dll']
(drv/'turnip-hybrid.json').write_text(json.dumps({'file_format_version':'1.0.0','ICD':{'api_version':'1.4.358','library_path':'.\\viogpuopengl.dll'}},indent=2))
new.append('turnip-hybrid.json')
inf=drv/'virtio_wddm_rs.inf';s=inf.read_text(encoding='utf-8-sig')
def replace(a,b):
    global s
    require(s.count(a)==1,'INF anchor '+a);s=s.replace(a,b,1)
s,n=re.subn(r'(?im)^(DriverVer\s*=\s*[^,\r\n]+,\s*)20\.15\.3\.0[ \t]*$',r'\g<1>20.15.4.0',s)
require(n==1,'R13 version')
replace('%13%\\viogpuopengl_arm64.dll','%13%\\viogpuopengl.dll')
replace('%13%\\freedreno_icd.aarch64.json','%13%\\turnip-hybrid.json')
def append(section,lines):
    global s
    matches=list(re.finditer(r'(?im)^(\['+re.escape(section)+r'\][ \t]*\n)(.*?)(?=^\[|\Z)',s,re.S))
    require(len(matches)==1,'missing section '+section)
    pos=matches[0].end(2);s=s[:pos]+'\n'+'\n'.join(lines)+'\n\n'+s[pos:]
append('SourceDisksFiles',[f'{n} = 1,,' for n in sorted(new)])
append('VirtioGpu_Files.Usermode',[f'{n},,,0' for n in sorted(new)])
inf.write_bytes(s.replace('\n','\r\n').encode('ascii'))
(drv/'virtio_wddm_rs.cat').unlink()
require(all(sha(drv/n)==d for n,d in core.items()),'native core changed')
P('core-hashes.json').write_text(json.dumps({p.name:sha(p) for p in drv.iterdir() if p.is_file() and p.suffix.lower()!='.inf'},indent=2))
for src,dst in [('Install.ps1','install.ps1'),('Rollback.ps1','uninstall.ps1'),('setup.iss','setup.iss'),('README-install.txt','README-install.txt')]:
    shutil.copy2(P('r142')/src,stage/dst)
shutil.copy2('r142/Test-Unified.ps1',probes/'Test-Unified.ps1')
shutil.copy2('compiled/r142-system-x64.exe',probes/'r142-system-x64.exe')
shutil.copy2('LICENSE',stage/'LICENSE.txt')
print('PASS exact R13 and tested R14.1 sources; native core preserved; hybrid aliases and INF composed')
