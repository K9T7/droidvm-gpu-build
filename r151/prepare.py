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
extract_exact('r142.zip','f9c2b41274f3fe5160d653b31db4a63f0d95f0f99906d0b60f883dd20dc5ad6a',stage)
extract_exact('r15.zip','5ebb22a9683b0807141ab816fb3759c31d98a2be6d57c13249694447553b9154',P('r15'))
drv=stage/'driver';probes=stage/'probes'
r=P('r15/R15Probe');m=json.loads((r/'manifest.json').read_text())
require(m['kind']=='r15-x86-aligned','wrong tested probe archive')
for n,d in m['files'].items():require(sha(r/n)==d,'probe file mismatch '+n)
core={p.name:sha(p) for p in drv.iterdir() if p.suffix.lower() in ('.sys','.dll','.exe','.json')}
new=[]
for p in sorted((r/'x86').glob('*.dll'))+sorted((r/'x86').glob('*.exe')):
    if p.name=='r14-probe-x86.exe':continue
    if p.name=='gles-probe-x86.exe':
        require(machine(p.read_bytes())==0x14c,'GLES probe PE');shutil.copy2(p,probes/p.name);continue
    dest=drv/p.name
    if dest.exists():require(sha(dest)==sha(p),'shared dependency mismatch '+p.name)
    else:
        require(machine(p.read_bytes())==0x14c,'new file not x86 '+p.name)
        shutil.copy2(p,dest);new.append(p.name)
require(sha(P('gl.zip'))=='82f487cbbeb379969aacdbafbbb875bb72805fbeec5f7d8cf33c8309e738b1a3','GL artifact hash')
with zipfile.ZipFile('gl.zip') as z:
    a=json.loads(z.read('flat-runtime.json'))
    require(a['family']=='opengl' and a['sources']['parent']=='a200f63c5234bf36f2dc49f4fb76f9ec9b9a3a5e','GL source mismatch')
    for n,dest in [('viogpuopengl_x86.dll',drv),('system-probe-x86.exe',probes)]:
        data=z.read(n)
        require(machine(data)==0x14c and hashlib.sha256(data).hexdigest()==a['files'][n]['sha256'],'x86 artifact mismatch')
        require(not (dest/n).exists(),'unexpected overwrite')
        (dest/n).write_bytes(data)
        if dest==drv:new.append(n)
(drv/'turnip-wow.json').write_text(json.dumps({'file_format_version':'1.0.0','ICD':{'api_version':'1.4.358','library_path':'.\\viogpuopengl_x86.dll'}},indent=2))
new.append('turnip-wow.json')
inf=drv/'virtio_wddm_rs.inf';s=inf.read_text(encoding='utf-8-sig')
s,n=re.subn(r'(?im)^(DriverVer\s*=\s*[^,\r\n]+,\s*)20\.15\.4\.0[ \t]*$',r'\g<1>20.15.5.0',s)
require(n==1,'R14.2 version')
def append(section,lines):
    global s
    matches=list(re.finditer(r'(?im)^(\['+re.escape(section)+r'\][ \t]*\n)(.*?)(?=^\[|\Z)',s,re.S))
    require(len(matches)==1,'missing section '+section)
    pos=matches[0].end(2);s=s[:pos]+'\n'+'\n'.join(lines)+'\n\n'+s[pos:]
require('OpenGLDriverNameWow' not in s and 'VulkanDriverNameWow' not in s,'unexpected WOW entries')
append('SourceDisksFiles',[f'{n} = 1,,' for n in sorted(new)])
append('VirtioGpu_Files.Usermode',[f'{n},,,0' for n in sorted(new)])
append('VirtioGpu_DeviceSettings',[r'HKR,,OpenGLDriverNameWow,0x00010000,"%13%\viogpuopengl_x86.dll"',r'HKR,,OpenGLVersionWow,0x00010001,1',r'HKR,,OpenGLFlagsWow,0x00010001,1',r'HKR,,VulkanDriverNameWow,0x00000000,"%13%\turnip-wow.json"'])
inf.write_bytes(s.replace('\n','\r\n').encode('ascii'))
(drv/'virtio_wddm_rs.cat').unlink()
require(all(sha(drv/n)==d for n,d in core.items()),'R14.2 core changed')
P('core-hashes.json').write_text(json.dumps({p.name:sha(p) for p in drv.iterdir() if p.is_file() and p.suffix.lower()!='.inf'},indent=2))
for src,dst in [('Install.ps1','install.ps1'),('Rollback.ps1','uninstall.ps1'),('setup.iss','setup.iss'),('README-install.txt','README-install.txt'),('Vendor.ps1','Vendor.ps1')]:
    shutil.copy2(P('r151')/src,stage/dst)
shutil.copy2('r151/Test-Unified.ps1',probes/'Test-Unified.ps1')
for arch,pe in [('x86',0x14c),('arm64',0xaa64)]:
    p=P('compiled')/f'r151-system-{arch}.exe'
    require(machine(p.read_bytes())==pe,'probe PE '+arch);shutil.copy2(p,probes/p.name)
print('PASS exact R14.2 core preserved, tested x86 payload and WOW INF composed')
