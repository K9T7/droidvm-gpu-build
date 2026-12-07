from pathlib import Path
import sys,re
p=Path(sys.argv[1]); s=p.read_text()
anchor='        GPUId(chip_id=0xffff44050000, name="Adreno (TM) 830"),'
line='        GPUId(chip_id=0x44050000, name="Adreno (TM) 830"), # DroidVM guest A830'
assert s.count(anchor)==1, 'Expected Mesa Adreno 830 device table missing'
if line in s: sys.exit(0)
assert s.count('GPUId(chip_id=0x44050000,')==0, 'Unexpected existing A830 alias'
s=s.replace(anchor,line+'\n'+anchor,1)
p.write_text(s)
print('A830 virtual ID 0x44050000 mapped to existing A830 properties')
