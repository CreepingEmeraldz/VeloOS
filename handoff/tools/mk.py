# mk.py HOST_DIR LOG TARGET…: make as bin/figos runs it on Windows
import os,subprocess,sys,time
d,log,*t=sys.argv[1:]
M=r'C:\msys64'
env=dict(os.environ,PYTHON=sys.executable.replace('\\','/'),MSYSTEM='CLANG64',CHERE_INVOKING='1',FIGOS_HOST_TIMING='warn')
env['PATH']=os.pathsep.join([M+r'\clang64\bin',M+r'\usr\bin',env['PATH']])
t0=time.time()
with open(log,'w') as f: r=subprocess.run([M+r'\usr\bin\make.exe','-j8',*t],cwd=d,env=env,stdout=f,stderr=subprocess.STDOUT).returncode
print(log[-14:],'exit',r,'%.0f s'%(time.time()-t0))
