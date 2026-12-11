import pathlib,hashlib,json,struct,zipfile,re,shutil
P=pathlib.Path
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def req(b,m):
    if not b:raise RuntimeError(m)
def pe(p):
    b=p.read_bytes();o=struct.unpack_from('<I',b,60)[0]
    req(b[:2]==b'MZ' and b[o:o+4]==b'PE\0\0','invalid PE '+str(p))
    return struct.unpack_from('<H',b,o+4)[0]
def unpack(p,h,dest):
    req(sha(p)==h,'archive digest '+str(p))
    with zipfile.ZipFile(p) as z:
        seen=set()
        for i in z.infolist():
            name=i.filename.replace('\\','/')
            q=pathlib.PurePosixPath(name)
            req(q.parts and not q.is_absolute() and '..' not in q.parts and ':' not in name,'unsafe ZIP member')
            req(str(q).casefold() not in seen,'duplicate ZIP path')
            seen.add(str(q).casefold())
            out=dest.joinpath(*q.parts)
            if i.is_dir() or name.endswith('/'):out.mkdir(parents=True,exist_ok=True)
            else:
                out.parent.mkdir(parents=True,exist_ok=True)
                with z.open(i) as f,out.open('xb') as g:shutil.copyfileobj(f,g)
stage=P('stage')
unpack(P('baseline.zip'),'4cb5c5327b4becce400d75d44ff6acaec0f980492c172b9dab28617fff85abc3',stage)
drv=stage/'driver'
core={p.name:sha(p) for p in drv.iterdir() if p.is_file() and p.suffix.lower() not in ('.inf','.cat')}
req({'virtio_wddm_rs.sys','dx11um_virtio.dll','dx12um_virtio.dll','viogpu_gl_loader_x64.dll','viogpu_gl_loader_x86.dll','viogpu_gl_vk_x64.dll','viogpu_gl_vk_x86.dll'}<=set(core),'baseline dependencies missing')
artifacts={
 'd3d11-x64':'afe208bb48a6884155e596c95c1beb6b09a859245a7644a61dcdd76b821dc0b8',
 'd3d11-x86':'88e5f29c1a7f81dd154f080e4163770be8eba467b99fef601d7234d377cb640f',
 'd3d12-x64':'7350f55eaab09ee068f52ea373176b154512c0f39327cbf9f9a5adfc77179666',
 'd3d12-x86':'8323490b4ec21285bc8c7e26028131e6fb5aaf87c5d25b7854313c6faae3bf3d'}
added=[]
for key,digest in artifacts.items():
    family,arch=key.split('-')
    root=P('umd')/key
    unpack(P(key+'.zip'),digest,root)
    receipt=json.loads((root/'receipt.json').read_text())
    name=('dx11' if family=='d3d11' else 'dx12')+'um_virtio_'+arch+'.dll'
    p=root/name
    req(receipt['arch']==arch and receipt['family']==family and receipt['filename']==name and receipt['sha256']==sha(p),'receipt mismatch '+key)
    req(receipt['baseline_zip_sha256']=='4cb5c5327b4becce400d75d44ff6acaec0f980492c172b9dab28617fff85abc3','baseline receipt mismatch')
    req(pe(p)=={'x64':0x8664,'x86':0x14c}[arch],'PE mismatch '+key)
    req(not (drv/name).exists(),'unexpected overwrite')
    shutil.copy2(p,drv/name);added.append(name)
for name in ('dx11um_hybrid.dll','dx12um_hybrid.dll'):
    p=P('proxies')/name
    req(pe(p)==0xaa64,'ARM64X base machine')
    req(not (drv/name).exists(),'unexpected overwrite')
    shutil.copy2(p,drv/name);added.append(name)
inf=drv/'virtio_wddm_rs.inf';s=inf.read_text(encoding='utf-8-sig')
s,n=re.subn(r'(?im)^(DriverVer\s*=\s*[^,\r\n]+,\s*)20\.15\.5\.0[ \t]*$',r'\g<1>20.16.2.0',s);req(n==1,'driver version anchor')
old=r'%13%\dx11um_virtio.dll,%13%\dx11um_virtio.dll,%13%\dx12um_virtio.dll'
new=r'%13%\dx11um_hybrid.dll,%13%\dx11um_hybrid.dll,%13%\dx12um_hybrid.dll'
req(s.count(old)==1,'native UMD anchor');s=s.replace(old,new)
req(not re.search(r'(?im)^HKR,,\s*UserModeDriverNameWow\s*,',s),'unexpected existing WOW D3D registration')
def append(section,lines):
    global s
    m=list(re.finditer(r'(?im)^(\['+re.escape(section)+r'\][ \t]*\n)(.*?)(?=^\[|\Z)',s,re.S))
    req(len(m)==1,'section '+section)
    pos=m[0].end(2);s=s[:pos]+'\n'+'\n'.join(lines)+'\n\n'+s[pos:]
append('SourceDisksFiles',[f'{n} = 1,,' for n in added])
append('VirtioGpu_Files.Usermode',[f'{n},,,0' for n in added])
append('VirtioGpu_DeviceSettings',[r'HKR,,UserModeDriverNameWow,0x00010000,<>,%13%\dx11um_virtio_x86.dll,%13%\dx11um_virtio_x86.dll,%13%\dx12um_virtio_x86.dll'])
inf.write_bytes(s.replace('\n','\r\n').encode('ascii'))
(drv/'virtio_wddm_rs.cat').unlink()
req(all(sha(drv/n)==h for n,h in core.items()),'existing driver payload changed')
P('core-hashes.json').write_text(json.dumps({p.name:sha(p) for p in drv.iterdir() if p.is_file() and p.suffix.lower()!='.inf'},indent=2))
# The original diagnostic suite is preserved except for the expected driver version.
unpack(P('d3d-probes.zip'),'ebfda6e6faa9dd8c648f086d41c80f9bec1faf50ba4142d86d1176ed467405c7',P('d3d'))
for p in (P('d3d')/'R16Probe').glob('r16-d3d-*.exe'):
    shutil.copy2(p,stage/'probes'/p.name)
for src,dst in [('Install.ps1','install.ps1'),('Rollback.ps1','uninstall.ps1'),('setup.iss','setup.iss'),('README-install.txt','README-install.txt')]:
    shutil.copy2(P('r162')/src,stage/dst)
shutil.copy2('r162/Test-Direct3D.ps1',stage/'probes'/'Test-Direct3D.ps1')
shutil.copy2('r162/Test-Unified.ps1',stage/'probes'/'Test-Unified.ps1')
shutil.copy2('r162/Test-GPU.cmd',stage/'probes'/'Test-GPU.cmd')
print('PASS original R15.3 driver binaries preserved, six new UMD/proxy DLLs added; new catalog required')
