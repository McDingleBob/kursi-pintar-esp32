"""Jalankan pada laptop yang berada di Wi-Fi ESP32. Tidak membuka port ke LAN."""
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs,urlsplit
from getpass import getpass
import requests,ipaddress,json,re,sys,webbrowser,os
from requests.auth import HTTPDigestAuth
ROOT=Path(__file__).resolve().parent
IP=os.environ.get('KURSI_IP','192.168.0.101')
if not ipaddress.IPv4Address(IP).is_private:raise ValueError('Gunakan IP privat ESP32')
HOST='127.0.0.1:8791'
URL='http://'+IP
auth=None
def config():
 global auth
 user=os.getenv('KURSI_USER')
 pwd=os.getenv('KURSI_PASSWORD')
 if '--profil-lokal' in sys.argv:
  s=(ROOT.parent/'KursiPintar'/'KursiPintar.ino').read_text(encoding='utf8')
  user,pwd=[re.search(r'\b'+k+r'\s*=\s*"([^"]+)"',s)[1] for k in ['DASH_USER','DASH_PASS']]
 if not user:user=input('Pengguna ESP32 [admin] : ') or 'admin'
 if not pwd:pwd=getpass('Sandi dasbor ESP32 : ')
 auth=(user,pwd)
def call(path,body=None):
 global auth
 def fetch():
  return requests.request('POST' if body else 'GET',URL+path,data=body,auth=auth,headers={'X-Kursi':'1'},allow_redirects=False,timeout=2.6)
 r=fetch()
 if r.status_code==401 and 'digest' in r.headers.get('WWW-Authenticate','').lower() and isinstance(auth,tuple):
  auth=HTTPDigestAuth(*auth)
  r=fetch()
 return r
class Handler(BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def send(self,status,content,mime='text/plain; charset=utf-8'):
  if isinstance(content,str):content=content.encode()
  self.send_response(status)
  for k,v in {'Content-Type':mime,'Cache-Control':'no-store','X-Frame-Options':'DENY','X-Content-Type-Options':'nosniff','Content-Length':str(len(content))}.items():self.send_header(k,v)
  self.end_headers()
  try:self.wfile.write(content)
  except OSError:pass
 def do_POST(self):self.handle_route(True)
 def do_GET(self):self.handle_route(False)
 def handle_route(self,post):
  if self.headers.get('Host')!=HOST or self.headers.get('Origin','http://'+HOST)!='http://'+HOST:return self.send(403,'Akses lokal saja')
  u=urlsplit(self.path)
  n=u.path[1:] or 'index.html'
  if n in ['index.html','style1.css','config.js','script.js','exceljs.min.js','KursiML.js'] and not post:
   f=ROOT/'docs'/n if n!='KursiML.js' else ROOT.parent/'Kursi-Final'/n
   if n=='KursiML.js' and not f.exists():f=ROOT/n
   if not f.is_file():return self.send(404,'Tidak tersedia')
   b=f.read_bytes()
   if n=='index.html':b=b.replace(b'<script src="script.js"',b'<script src="KursiML.js"></script><script src="script.js"')
   return self.send(200,b,{'.css':'text/css','.js':'text/javascript','.html':'text/html'}[f.suffix]+'; charset=utf-8')
  if self.headers.get('X-Kursi')!='1':return self.send(403,'Gunakan dasbor')
  try:
   if n=='data' and not post:
    q=parse_qs(u.query)
    seq=int(q.get('after',['0'])[0]);boot=int(q.get('boot',['0'])[0])
    r=call(f'/data?after={seq}&boot={boot}')
   elif n=='kalibrasi' and post:
    length=int(self.headers.get('Content-Length','0'))
    if not 0<length<=250:return self.send(400,'Ukuran salah')
    data=json.loads(self.rfile.read(length))
    op=data['op'];kg=float(data['kg']);step=int(data['step'])
    if op not in ['nol','1','2','3','4','cancel','tare'] or not 1<=kg<=10:return self.send(400,'Cek beban dan langkah')
    if data['legacy']:
     if op in ['cancel','tare']:return self.send(400,'Tidak didukung')
     r=call(f'/cal?op={op}&kg={kg}')
    else:
     if op.isdigit() and int(op)!=step:return self.send(409,'Ikuti urutan LC')
     r=call('/cmd',dict(op='corner' if op.isdigit() else 'start' if op=='nol' else op,mass=kg,step=step))
   else:return self.send(404,'Tidak tersedia')
   self.send(r.status_code,r.content if r.ok or post else 'Periksa koneksi dan sandi dasbor.')
  except requests.RequestException:self.send(502,'ESP32 tidak merespons')
  except (ValueError,TypeError,KeyError):self.send(400,'Parameter tidak valid')
if __name__=='__main__':
 config()
 server=ThreadingHTTPServer(('127.0.0.1',8791),Handler)
 print('http://'+HOST,flush=True)
 if '--tanpa-browser' not in sys.argv:webbrowser.open('http://'+HOST)
 server.serve_forever()
