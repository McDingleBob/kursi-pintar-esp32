"""Kirim bacaan terkini melalui laptop. Tidak merekam arsip atau mengirim perintah ESP."""
from pathlib import Path
import requests, time,json,os,webbrowser,sys,subprocess,socket,socket
BASE=Path(__file__).resolve().parent
STOP=BASE/'stop-relay.flag'
URL='http://127.0.0.1:8791'
def ready():
 try:return requests.get(URL+'/config.js',timeout=2).content==(BASE/'docs/config.js').read_bytes()
 except requests.RequestException:return False
def main():
 if not ready():
  subprocess.Popen([sys.executable,str(BASE/'hub.py'),'--profil-lokal','--tanpa-browser'])
  for i in range(15):
   time.sleep(.35)
   if ready():break
  else:raise SystemExit('Penghubung lokal belum tersedia.')
 if '--tanpa-browser' not in sys.argv:webbrowser.open(URL)
 guard=socket.socket()
 try:guard.bind(('127.0.0.1',8792))
 except OSError:return
 guard=socket.socket()
 try:guard.bind(('127.0.0.1',8792))
 except OSError:return
 STOP.unlink(missing_ok=True)
 cfg=json.loads((BASE/'docs/config.js').read_text().split('=',1)[1].strip().rstrip(';'))
 user,pwd=[x.split(': ',1)[1] for x in (BASE.parent/'Akses-ErgoSense.txt').read_text().splitlines()[1:3]]
 token=None; expires=0
 session=requests.Session()
 print('Pemantauan aktif. Jalankan Hentikan-Relay.cmd untuk berhenti.',flush=True)
 while not STOP.exists():
  try:
   if time.time()>expires:
    r=session.post('https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key='+cfg['apiKey'],json={'email':user,'password':pwd,'returnSecureToken':True},timeout=8)
    r.raise_for_status()
    token=r.json()['idToken'];expires=time.time()+3200
   target=cfg['databaseURL']+'/kursi/live.json'
   query={'auth':token}
   r=session.get(target,params=query,timeout=5);r.raise_for_status()
   live=r.json() or {}
   if not live.get('relay') and abs(time.time()*1000-live.get('time',0))<7000:
    time.sleep(3);continue
   r=session.get(URL+'/data?after=0&boot=0',headers={'X-Kursi':'1'},timeout=4);r.raise_for_status()
   if r.text.lstrip().startswith('{'):
    data=r.json();f=data['frames'][-1]
    v=f[:2]+[f[i+5] if f[2]&(1<<i) else None for i in range(4)]+(f[13:17] if data['cal'] else [None]*4)+[f[17] if f[4]&1 else None]+(f[18:20] if f[4]&2 else [None,None])+[f[21+i*2]+data['ref'][8+i] if f[2]&(16<<i) else None for i in range(3)]
   else:
    v=[float(x) if x else None for x in r.text.strip().splitlines()[-1].split(',')]
   if len(v)!=16:raise ValueError('format')
   if live.get('relay') and json.loads(live['v'])[:2]==v[:2]:time.sleep(2);continue
   names=['LC1','LC2','LC3','LC4','VL1','VL2','VL3']
   missing=[n for n,x in zip(names,v[2:6]+v[13:]) if x is None]
   packet={'v':json.dumps(v,allow_nan=False),'alert':', '.join(missing)+' tidak terbaca' if missing else '', 'time':{'.sv':'timestamp'},'relay':True,'pred':{'title':'Sensor aktif','note':'Jalankan ML dari dasbor lokal.'}}
   r=session.put(target,params=query,json=packet,timeout=5)
   if r.status_code==401:expires=0
   r.raise_for_status()
  except (requests.RequestException,ValueError,KeyError,IndexError,TypeError):
   time.sleep(3)
  time.sleep(2)
if __name__=='__main__':main()


