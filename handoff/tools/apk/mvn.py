# a small Maven resolver: transitive jars and aars, the highest version wins
import sys, os, re, urllib.request, urllib.error, xml.etree.ElementTree as ET, concurrent.futures as cf, json
REPOS=["https://dl.google.com/dl/android/maven2/","https://repo1.maven.org/maven2/"]
HERE=os.path.dirname(os.path.abspath(__file__)); CACHE=os.path.join(HERE,"m2")
def fetch(path, need=True):
    f=os.path.join(CACHE,path.replace("/",os.sep))
    if os.path.exists(f): return f
    for r in (REPOS if path.startswith(("androidx/","com/google/android","com/android")) else REPOS[::-1]):
        try:
            req=urllib.request.Request(r+path,headers={"User-Agent":"maven-client"})
            d=urllib.request.urlopen(req,timeout=120).read()
            os.makedirs(os.path.dirname(f),exist_ok=True)
            open(f+".p","wb").write(d); os.replace(f+".p",f); return f
        except urllib.error.HTTPError as e:
            if e.code not in (404,403): raise
    if need: raise SystemExit("not found "+path)
def base(g,a,v): return f"{g.replace('.','/')}/{a}/{v}/{a}-{v}"
NS="{http://maven.apache.org/POM/4.0.0}"
poms={}
def pom(g,a,v):
    k=(g,a,v)
    if k in poms: return poms[k]
    t=ET.parse(fetch(base(g,a,v)+".pom")).getroot()
    for e in t.iter(): e.tag=e.tag.replace(NS,"")
    props={}; dm={}
    p=t.find("parent")
    if p is not None:
        P=pom(p.findtext("groupId").strip(),p.findtext("artifactId").strip(),p.findtext("version").strip())
        props.update(P["props"]); dm.update(P["dm"])
    props.update({"project.version":v,"project.groupId":g,"version":v,"groupId":g,"pom.version":v})
    if t.find("properties") is not None:
        for e in t.find("properties"): props[e.tag]=(e.text or "").strip()
    def sub(s):
        if s is None: return None
        for _ in range(5): s=re.sub(r"\$\{([^}]+)\}",lambda m:props.get(m[1],m[0]),s)
        return s.strip()
    for d in t.findall("dependencyManagement/dependencies/dependency"):
        G,A,V=sub(d.findtext("groupId")),sub(d.findtext("artifactId")),sub(d.findtext("version"))
        if d.findtext("scope")=="import": dm.update(pom(G,A,V)["dm"])
        else: dm[(G,A)]=V
    deps=[]
    for d in t.findall("dependencies/dependency"):
        G,A,V,S=sub(d.findtext("groupId")),sub(d.findtext("artifactId")),sub(d.findtext("version")),d.findtext("scope") or "compile"
        if S not in("compile","runtime") or d.findtext("optional")=="true": continue
        V=V or dm.get((G,A))
        if V is None: continue
        deps.append((G,A,V.strip("[]").split(",")[0]))
    r=poms[k]=dict(props=props,dm=dm,deps=deps,pack=(t.findtext("packaging") or "jar").strip())
    return r
def key(v): return [(1,int(x),"") if x.isdigit() else (0,0,x) for x in re.split(r"[.\-]",v)]+[(0.5,0,"")]
def resolve(roots,force={}):
    best={}; todo=list(roots)
    while todo:
        g,a,v=todo.pop()
        v=force.get(f"{g}:{a}",v)
        if (g,a) in best and key(best[(g,a)])>=key(v): continue
        best[(g,a)]=v
        todo+=pom(g,a,v)["deps"]
    # only what is still reachable from the winners
    seen=set(); todo=[(g,a) for g,a,_ in roots]
    while todo:
        k=todo.pop()
        if k in seen: continue
        seen.add(k); todo+=[(g,a) for g,a,_ in pom(*k,best[k])["deps"]]
    return {k:best[k] for k in seen}
def files(res):
    def one(kv):
        (g,a),v=kv; p=pom(g,a,v)["pack"]
        if p=="pom": return None
        return fetch(base(g,a,v)+"."+("aar" if p=="aar" else "jar"),False) or fetch(base(g,a,v)+".aar",False)
    with cf.ThreadPoolExecutor(12) as ex: return [f for f in ex.map(one,sorted(res.items())) if f]
if __name__=="__main__":
    out=sys.argv[1]; force=dict(x.split("==") for x in sys.argv[2:] if "==" in x)
    roots=[]; dm={}
    for x in sys.argv[2:]:
        if "==" in x: continue
        q=x.split(":")
        if q[0]=="bom": dm.update(pom(*q[1:])["dm"]); continue
        if len(q)==2: q.append(dm[(q[0],q[1])])
        roots.append(tuple(q))
    res=resolve(roots,force); fs=files(res)
    json.dump(fs,open(os.path.join(HERE,out+".json"),"w"),indent=0); print(out,len(fs),"files",sum(map(os.path.getsize,fs))>>20,"MB")
