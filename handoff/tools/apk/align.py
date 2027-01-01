# the app's runtime libraries as Gradle picks them: the highest version, the modules' own constraints and the BOM's counted
import re,json,os,concurrent.futures as cf
from mvn import *
g=open(r"F:\CMFfigos\figOS\companion\android\app\build.gradle.kts",encoding="utf8").read()
bom=pom("androidx.compose","compose-bom","2024.10.01")["dm"]; roots=[]
for x in re.findall(r'^\s+implementation\("([^"]+)"\)',g,re.M):
    q=x.split(":"); roots.append((q[0],q[1],q[2] if len(q)>2 else bom[(q[0],q[1])]))
roots.append(("org.jetbrains.kotlin","kotlin-stdlib","2.0.0"))
def cons(k):
    (G,A),v=k; f=fetch(base(G,A,v)+".module",False); r=[]
    if f:
        for V in json.load(open(f,encoding="utf8")).get("variants",[]):
            if V.get("attributes",{}).get("org.gradle.usage")!="java-runtime": continue
            if V.get("attributes",{}).get("org.gradle.category","library")!="library": continue
            for c in V.get("dependencyConstraints",[])+V.get("dependencies",[]):
                x=c.get("version",{}); x=x.get("requires") or x.get("strictly")
                if x and "[" not in x: r.append(((c["group"],c["module"]),x))
    return r
force={}
for n in range(12):
    res=resolve(roots,force)
    with cf.ThreadPoolExecutor(12) as e: cs=[c for l in e.map(cons,res.items()) for c in l]+list(bom.items())
    up={}
    cs+=[((k[0],k[1]+x),v) for k,v in cs for x in('-android','-jvm') if (k[0],k[1]+x) in res]        # (a pom names the platform's module itself)
    for k,v in cs:
        if k in res and key(v)>key(res[k]) and key(v)>key(up.get(k,"0")): up[k]=v
    print("round",n,len(res),"raised",{":".join(k):f"{res[k]} > {v}" for k,v in up.items()})
    if not up: break
    force.update({":".join(k):v for k,v in up.items()})
fs=files(res); json.dump(fs,open("app.json","w"),indent=0); print(len(fs)); print(sorted(f"{a}:{v}" for (g,a),v in res.items()))
