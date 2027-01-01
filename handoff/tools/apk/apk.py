# apk.py OUT.apk : the companion as an APK with Google's own tools (manifest-merger, aapt2, d8, apksig), no SDK
import sys,re,os,json,zipfile,struct,glob,subprocess,shutil,time
sys.argv,OUT=[sys.argv[0]],os.path.abspath(sys.argv[1])
import build as b
from build import O,P,A,JAVA,ANDROID,sh
J=lambda n:json.load(open(n+".json"))
g=open(os.path.join(P,"..","build.gradle.kts"),encoding="utf8").read()
VC=re.search(r"versionCode = (\d+)",g)[1]; VN=re.search(r'versionName = "([^"]+)"',g)[1]
def die(r):
    if r.returncode: print((r.stdout+r.stderr)[-3500:]); sys.exit(1)
# 1 the manifest, the libraries' merged in
libs=[]
for f in A:
    if f.endswith(".aar"):
        d=O+"/mf/"+os.path.basename(f)[:-4]; os.makedirs(d,exist_ok=True)
        with zipfile.ZipFile(f) as z: open(d+"/AndroidManifest.xml","wb").write(z.read("AndroidManifest.xml"))
        libs.append((d+"/AndroidManifest.xml").replace("\\","/"))
main=O+"/mf/main.xml"; t=open(P+"/main/AndroidManifest.xml",encoding="utf8").read()
open(main,"w",encoding="utf8").write(t.replace("<manifest ",'<manifest package="com.idk.companion" ',1))
MF=O+"/AndroidManifest.xml"
r=sh(JAVA,"-cp",";".join(J("merger")),"com.android.manifmerger.Merger","--main",main,"--libs",os.pathsep.join(libs),"--property","PACKAGE=com.idk.companion","--property","VERSION_CODE="+VC,
     "--property","VERSION_NAME="+VN,"--property","MIN_SDK_VERSION=26","--property","TARGET_SDK_VERSION=34","--out",MF); die(r); print((r.stdout+r.stderr)[-600:])
m=open(MF,encoding="utf8").read()
assert "${" not in m and 'package="com.idk.companion"' in m
if "extractNativeLibs" not in m: m=m.replace("<application",'<application\n        android:extractNativeLibs="false"',1); open(MF,"w",encoding="utf8").write(m)
# 2 resources and R
b.res.__globals__["shutil"]=shutil
src=open("build.py",encoding="utf8").read(); s=src[src.index("def res():"):src.index("def kc(")]
i=s.index("    m=open(P+"); s=s[:i]+s[s.index("\n",i)+1:]                                  # (this manifest, not the test's)
exec(s,b.__dict__); b.res()
assert os.path.getmtime(O+"/app.apk")>time.time()-60
# 3 the code
if b.main(): sys.exit(1)
if not any(x.endswith(".class") for _,_,f in os.walk(O+"/r") for x in f): sys.exit("no R")
cj=O+"/code.jar"
with zipfile.ZipFile(cj,"w") as z:
    for d in (O+"/main",O+"/r"):
        for p,_,fs in os.walk(d):
            for f in fs:
                if f.endswith(".class"): z.write(os.path.join(p,f),os.path.relpath(os.path.join(p,f),d).replace("\\","/"))
dx=O+"/dex"; shutil.rmtree(dx,ignore_errors=True); os.makedirs(dx)
j=b.jars(A)
r=sh(JAVA,"-Xmx3g","-cp",J("r8")[0],"com.android.tools.r8.D8","--release","--min-api","26","--lib",ANDROID,"--lib",os.path.dirname(os.path.dirname(JAVA)),"--output",dx,cj,*j); die(r); print((r.stdout+r.stderr)[-1200:])
# 4 packed: resources.arsc and the .so stored and aligned, the rest pressed
os.makedirs(os.path.dirname(OUT),exist_ok=True); un=O+"/unsigned.apk"; seen={}
def files():
    with zipfile.ZipFile(O+"/app.apk") as z:
        for i in z.infolist(): yield i.filename,z.read(i),i.compress_type==0
    for f in sorted(glob.glob(dx+"/*.dex")): yield os.path.basename(f),open(f,"rb").read(),False
    sv={}
    for f in j:
        with zipfile.ZipFile(f) as z:
            for n in z.namelist():
                if n.endswith((".class","/")) or n.startswith(("META-INF/maven","META-INF/proguard","META-INF/com.android","META-INF/versions")) : continue
                if n.startswith("META-INF/services/"): sv.setdefault(n,[]).append(z.read(n)); continue
                if n.endswith((".kotlin_builtins",".properties",".bin",".version",".kotlin_module")) and not n.endswith("MANIFEST.MF"): yield n,z.read(n),False
    for n,v in sv.items(): yield n,b"\n".join(v),False
    for f in A:
        if f.endswith(".aar"):
            with zipfile.ZipFile(f) as z:
                for n in z.namelist():
                    if n.startswith("jni/") and n.endswith(".so"): yield "lib/"+n[4:],z.read(n),True
with zipfile.ZipFile(un,"w") as z:
    for n,d,raw in files():
        if n in seen: continue
        seen[n]=1; i=zipfile.ZipInfo(n,(2026,1,1,0,0,0)); raw=raw or n=="resources.arsc"
        i.compress_type=0 if raw else 8
        if raw:
            al=16384 if n.endswith(".so") else 4; at=z.fp.tell()+30+len(n.encode()); pad=-at%al
            if pad<6: pad+=al                                          # (always there: the signer moves files and reads the alignment from it)
            i.extra=struct.pack("<HHH",0xD935,pad-4,al)+b"\0"*(pad-6)
        z.writestr(i,d)
# 5 signed with the usual debug key, kept for the next build
ks=os.path.expanduser("~/.android/debug.keystore")
if not os.path.exists(ks):
    os.makedirs(os.path.dirname(ks),exist_ok=True)
    die(sh(os.path.join(os.path.dirname(JAVA),"keytool.exe"),"-genkeypair","-keystore",ks,"-storepass","android","-keypass","android","-alias","androiddebugkey","-keyalg","RSA","-keysize","2048","-validity","10950","-dname","CN=Android Debug,O=Android,C=US"))
os.makedirs(O+"/sign",exist_ok=True)
open(O+"/sign/Sign.java","w").write('''import com.android.apksig.*;import java.io.*;import java.security.*;import java.security.cert.*;import java.util.*;
public class Sign{public static void main(String[] a)throws Exception{KeyStore k=KeyStore.getInstance(new File(a[2]),"android".toCharArray());
var c=new ApkSigner.SignerConfig.Builder("debug",(PrivateKey)k.getKey("androiddebugkey","android".toCharArray()),List.of((X509Certificate)k.getCertificate("androiddebugkey"))).build();
new ApkSigner.Builder(List.of(c)).setInputApk(new File(a[0])).setOutputApk(new File(a[1])).setMinSdkVersion(26).setAlignFileSize(true).setV1SigningEnabled(false).setV2SigningEnabled(true).setV3SigningEnabled(true).build().sign();
var r=new ApkVerifier.Builder(new File(a[1])).setMinCheckedPlatformVersion(26).build().verify();
System.out.println("verified "+r.isVerified()+" v2 "+r.isVerifiedUsingV2Scheme()+" v3 "+r.isVerifiedUsingV3Scheme()+" "+r.getErrors()+r.getWarnings());if(!r.isVerified())System.exit(1);}}''')
ecj=[f for f in b.T if "ecj" in f][0]
die(sh(JAVA,"-jar",ecj,"-source","21","-target","21","-nowarn","-cp",J("apksig")[0],"-d",O+"/sign",O+"/sign/Sign.java"))
r=sh(JAVA,"-cp",J("apksig")[0]+";"+O+"/sign","Sign",un,OUT,ks); print(r.stdout[-600:]); die(r)
with zipfile.ZipFile(OUT) as z:                                        # as Android's installer looks at them
    for i in z.infolist():
        z.fp.seek(i.header_offset); h=z.fp.read(30); at=i.header_offset+30+sum(struct.unpack("<HH",h[26:30])); al=16384 if i.filename.endswith(".so") else 4
        if (i.filename.endswith(".so") or i.filename=="resources.arsc") and (i.compress_type or at%al): sys.exit(f"{i.filename} at {at}: not aligned")
print(OUT,os.path.getsize(OUT)>>20,"MB",VN,VC,len(seen),"files")
