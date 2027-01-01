import zipfile,struct,sys
z=zipfile.ZipFile(sys.argv[1]); bad=0
for i in z.infolist():
    z.fp.seek(i.header_offset); h=z.fp.read(30); n,e=struct.unpack("<HH",h[26:30]); at=i.header_offset+30+n+e
    if i.compress_type==0:
        so=i.filename.endswith(".so"); al=16384 if so else 4
        if at%al: bad+=1
        if so or i.filename=="resources.arsc" or at%al: print(i.filename,"at",at,"mod",al,"=",at%al)
print("stored but misaligned:",bad)
