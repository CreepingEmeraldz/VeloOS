import sys,os
from PIL import Image
d=r"C:\Users\idk\AppData\Local\Temp\claude\s\148111196998\scratchpad\kt\out\shots"
out=sys.argv[1]; im=[Image.open(os.path.join(d,n+".png")).convert("RGB") for n in sys.argv[2:]]
h=1100; im=[i.resize((i.width*h//i.height,h),Image.LANCZOS) for i in im]
s=Image.new("RGB",(sum(i.width+10 for i in im),h),(90,90,90)); x=0
for i in im: s.paste(i,(x,0)); x+=i.width+10
s.save(os.path.join(d,out))
