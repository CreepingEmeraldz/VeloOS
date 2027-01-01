import sys; sys.path.insert(0,".")
from mvn import fetch
import urllib.request,re,concurrent.futures as cf
def go(p):
    try: return p, bool(fetch(p,False))
    except Exception as e: return p,str(e)
x="org/robolectric/"
ps=[x+"android-all-instrumented/14-robolectric-10818077-i7/android-all-instrumented-14-robolectric-10818077-i7.jar",
 x+"android-all/14-robolectric-10818077/android-all-14-robolectric-10818077.jar",
 "com/android/tools/build/aapt2/8.5.2-11315950/aapt2-8.5.2-11315950-windows.jar"]
with cf.ThreadPoolExecutor(3) as e:
    for r in e.map(go,ps): print(*r)
