# build.py res|main|test|run [test classes] : the companion without Gradle
import sys,os,json,zipfile,subprocess,glob,shutil,time
H=os.path.dirname(os.path.abspath(__file__)); P=r"F:\CMFfigos\figOS\companion\android\app\src"; O=os.path.join(H,"out"); os.makedirs(O,exist_ok=True)
JAVA=glob.glob(H+"/v/**/java.exe",recursive=True)[0]
A=json.load(open(H+"/app.json")); K=json.load(open(H+"/kotlinc.json")); T=json.load(open(H+"/test.json"))
M=H+"/m2/org/robolectric/"; ANDROID=glob.glob(M+"android-all/*/*.jar")[0]; INST=glob.glob(M+"android-all-instrumented/*/*.jar")[0]
def jars(fs):
    r=[]
    for f in fs:
        if f.endswith(".aar"):
            j=os.path.join(O,"jars",os.path.basename(f)[:-4]+".jar")
            if not os.path.exists(j):
                os.makedirs(os.path.dirname(j),exist_ok=True)
                with zipfile.ZipFile(f) as z:
                    if "classes.jar" not in z.namelist(): continue
                    open(j,"wb").write(z.read("classes.jar"))
            r.append(j)
            with zipfile.ZipFile(f) as z:                       # (an aar may hold more jars: emoji2's, for one)
                for n in z.namelist():
                    if n.startswith("libs/") and n.endswith(".jar"):
                        e=j[:-4]+"-"+os.path.basename(n); open(e,"wb").write(z.read(n)); r.append(e); print("also",os.path.basename(e))
        else: r.append(f)
    return r
def sh(*a,**k):
    t=time.time(); r=subprocess.run(a,capture_output=True,text=True,encoding="utf8",errors="replace",**k)
    print(f"[{os.path.basename(a[0])} {time.time()-t:.0f}s exit {r.returncode}]"); return r
def args(name,l):
    f=os.path.join(O,name); open(f,"w",encoding="utf8").write("\n".join('"'+x.replace("\\","/")+'"' for x in l)); return "@"+f
def res():
    a=os.path.join(O,"aapt2.exe")
    if not os.path.exists(a):
        with zipfile.ZipFile(glob.glob(H+"/m2/com/android/tools/build/aapt2/*/*.jar")[0]) as z: open(a,"wb").write(z.read("aapt2.exe"))
    fl=[]; pk=[]
    for f in A:
        if not f.endswith(".aar"): continue
        z=zipfile.ZipFile(f); n=os.path.basename(f)[:-4]
        import re
        pk.append(re.search(r'package="([^"]+)"',z.read("AndroidManifest.xml").decode())[1])
        rs=[x for x in z.namelist() if x.startswith("res/") and not x.endswith("/")]
        if not rs: continue
        c=os.path.join(O,"flat",n+".zip")
        if not os.path.exists(c):
            d=os.path.join(O,"x",n); [z.extract(x,d) for x in rs]; os.makedirs(os.path.dirname(c),exist_ok=True)
            r=sh(a,"compile","--dir",d+"/res","-o",c)
            if r.returncode: print(r.stderr[-800:])
        fl.append(c)
    t0=1
    r=sh(a,"compile","--dir",P+"/main/res","-o",O+"/app.zip"); print(r.stderr[-2000:])
    m=open(P+"/main/AndroidManifest.xml",encoding="utf8").read().replace("<manifest ",'<manifest package="com.idk.companion" ',1).replace("</application>",'<service android:name="androidx.camera.core.impl.MetadataHolderService" android:exported="false" android:enabled="false"><meta-data android:name="androidx.camera.core.impl.MetadataHolderService.DEFAULT_CONFIG_PROVIDER" android:value="androidx.camera.camera2.Camera2Config$DefaultProvider"/></service></application>'); open(O+"/AndroidManifest.xml","w",encoding="utf8").write(m)
    shutil.rmtree(O+"/gen",ignore_errors=True); os.makedirs(O+"/gen")
    l=[a,"link","-I",ANDROID,"--manifest",O+"/AndroidManifest.xml","--min-sdk-version","26","--target-sdk-version","34","--auto-add-overlay","--non-final-ids",
       "--java",O+"/gen","--extra-packages",":".join(sorted(set(pk))),"-A",P+"/main/assets","-o",O+"/app.apk"]
    for c in fl+[O+"/app.zip"]: l+=["-R",c]
    r=sh(*l); print(r.stderr[-3000:])
    js=glob.glob(O+"/gen/**/*.java",recursive=True); ecj=[f for f in T if "ecj" in f][0]
    r=sh(JAVA,"-jar",ecj,"-source","17","-target","17","-nowarn","-proc:none","-cp",ANDROID,"-d",O+"/r",*js); print((r.stdout+r.stderr)[:1800])
def kc(name,src,cp,extra=()):
    d=os.path.join(O,name); shutil.rmtree(d,ignore_errors=True)
    pl=[f for f in K if "compose" in f][0]
    f=args(name+".args",["-Xplugin="+pl,"-jdk-home",os.path.dirname(os.path.dirname(JAVA)),"-no-stdlib","-no-reflect","-jvm-target","17","-cp",";".join(cp),"-d",d,*extra,*src])
    r=sh(JAVA,"-Xmx2g","-cp",";".join(K+[x for x in A if "coroutines-core-jvm" in x]),"org.jetbrains.kotlin.cli.jvm.K2JVMCompiler",f)
    open(O+"/"+name+".log","w",encoding="utf8").write(r.stdout+r.stderr)
    o=(r.stdout+r.stderr).splitlines(); o=[x for x in o if "error:" in x] or [x for x in o if "warning:" in x and "deprecated" not in x][:25]+(o[-5:] if r.returncode else [])
    print("\n".join(o[:70])); return r.returncode
MAIN=jars(A)+[ANDROID,O+"/r"]
def main(): return kc("main",glob.glob(P+"/main/java/**/*.kt",recursive=True),MAIN)
TL=[x for x in jars(T) if "kotlin-stdlib" not in x and "annotations-13" not in x and "ecj" not in x]
def test():
    js=[x for x in TL if "json-2" in x]
    return kc("test",glob.glob(P+"/test/java/**/*.kt",recursive=True)+glob.glob(H+"/shots/*.kt"),TL+[O+"/main"]+MAIN,("-Xfriend-paths="+(O+"/main").replace("\\","/"),))
def run(cs):
    c=O+"/conf/com/android/tools"; os.makedirs(c,exist_ok=True); f=lambda p:p.replace("\\","/")
    open(c+"/test_config.properties","w").write(f"android_merged_manifest={f(O)}/AndroidManifest.xml\nandroid_resource_apk={f(O)}/app.apk\nandroid_custom_package=com.idk.companion\nandroid_merged_assets={f(P)}/main/assets\n")
    dep=O+"/deps"; os.makedirs(dep,exist_ok=True)
    if not os.path.exists(dep+"/"+os.path.basename(INST)): shutil.copy(INST,dep)
    ui=any("Shots" in x for x in cs)
    cp=[O+"/test",O+"/main",O+"/r",O+"/conf"]+TL+jars(A)+[ANDROID]
    r=sh(JAVA,"-Xmx3g","-Drobolectric.offline=true","-Drobolectric.dependency.dir="+dep,"-Drobolectric.graphicsMode=NATIVE","-Dshots="+O+"/shots",
      "--add-opens=java.base/java.lang=ALL-UNNAMED","--add-opens=java.base/java.util=ALL-UNNAMED","-cp",";".join(cp),"org.junit.runner.JUnitCore",*cs)
    o=(r.stdout+r.stderr); open(O+"/run.txt","w",encoding="utf8").write(o); print(o[:200]); print(o[-3500:])
def shots(cs):
    import concurrent.futures as cf
    cp=[O+"/test",O+"/main",O+"/r",O+"/conf"]+TL+jars(A)+[ANDROID]
    def one(m): return subprocess.run([JAVA,"-Xmx1500m","-Drobolectric.offline=true","-Drobolectric.dependency.dir="+O+"/deps","-Drobolectric.graphicsMode=NATIVE","-Dshots="+O+"/shots",*(["-Dgpu=1","-Drobolectric.pixelCopyRenderMode=hardware"] if "glass" in m else []),
      "--add-opens=java.base/java.lang=ALL-UNNAMED","--add-opens=java.base/java.util=ALL-UNNAMED","-cp",";".join(cp),"One","com.idk.companion.ui.Shots"+(m.split(":")[0] if ":" in m else ""),m.split(":")[-1]],capture_output=True,text=True,encoding="utf8",errors="replace")
    with cf.ThreadPoolExecutor(4) as e:
        for r in e.map(one,cs): print("\n".join(x for x in (r.stdout+r.stderr).splitlines() if not x.startswith("WARN"))[:1800])
for a in (sys.argv[1:] if __name__=="__main__" else []):
    if a=="shots": shots(sys.argv[sys.argv.index("shots")+1:]); break
    if a=="res": res()
    elif a=="main":
        if main(): sys.exit(1)
    elif a=="test":
        if test(): sys.exit(1)
    elif a=="run": run(sys.argv[sys.argv.index("run")+1:]); break
