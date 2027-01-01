import time
def ed(p,reps):
    s=open(p,encoding='utf-8',newline='').read(); c='\r\n' in s; s=s.replace('\r\n','\n')
    for a,b in reps:
        assert s.count(a)==1,(p,s.count(a),a); s=s.replace(a,b)
    if c: s=s.replace('\n','\r\n')
    for i in range(20):
        try: open(p,'w',encoding='utf-8',newline='').write(s); return
        except OSError: time.sleep(.5)
    raise SystemExit(p)
