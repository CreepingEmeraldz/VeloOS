import sys; sys.path.insert(0,'.')
from mvn import *
import urllib.request
t=urllib.request.urlopen(REPOS[1]+"org/robolectric/android-all-instrumented/maven-metadata.xml",timeout=60).read().decode(); vs=re.findall(r"<version>([^<]+)",t)
for p in ("8.0.0","15-"):
    v=[x for x in vs if x.startswith(p) and x.endswith("-i7")][-1]; print(v, fetch(base("org.robolectric","android-all-instrumented",v)+".jar"))
