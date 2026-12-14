/*
 KursiPintar • ESP32 Dev Module (ESP32 klasik) • Serial 115200
 Library Manager: VL53L0X by Pololu. HX711 dibaca langsung, A gain 128.
 Wi-Fi lokal -> http://kursipintar.local/ atau IP di Serial Monitor 115200
 Urutan dari sisi orang duduk: depan kiri, depan kanan, belakang kiri, belakang kanan.
 Batas 20 kg per titik termasuk berat papan dan beban dinamis.
 Jangan uji dengan orang sebelum konstruksi dan kapasitas tiap titik diverifikasi.
*/
#include "secrets.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <Wire.h>
#include <VL53L0X.h>
#include <Preferences.h>
#include <ArduinoOTA.h>
#include <Update.h>



const char *HOST="kursipintar";



const int DT[]={36,39,34,35}, CK[]={33,25,26,27};
const int SDA_TOF=21, SCL_TOF=22;
const float WARN_KG=16, ON_KG=8, OFF_KG=5; // ambang awal eksperimen
WebServer web(80);
Preferences nvs;
const int XSHUT[]={18,17,16}, MOTOR=13;
VL53L0X tof[3];
bool live[3]={};
uint32_t lastFrame[3]={}, motorStart=0;
bool motor=false;
bool storageOK=false,online=false;
struct Config {
  uint32_t version=105;
  float zero[4]={}, gain[4]={}; // kg/count, boleh negatif
  float bias[3]={}; float x0=0,y0=0,upright[3]={},lean[3]={};
  bool calibrated=false,neutral=false;
} cfg, draft;
uint32_t revision=0; int stepNo=0;
double matrixLC[4][5];
float known=0;
uint32_t actionTime=0;

// Jendela sampel independen, dibuang bila data terputus.
// Empat bit per LC: 1 putus, 2 jenuh, 4 raw membeku, 8 lonjakan terisolasi.
// Ambang empiris untuk HX711 gain 128, frame 100 ms. Bukan proteksi mekanis.
const int JUMP_RAW=180000, PROOF_RAW=5000;
struct HealthGuard {
  int prev[4]={};
  uint32_t changed[4]={},previousMs=0;
  uint8_t seen=0,prior=0;
  uint16_t check(const int *raw,uint8_t ready,uint8_t sat,uint32_t now){
    uint16_t result=0;
    bool continuous=now-previousMs<=220;
    int delta[4]={};
    for(int i=0;i<4;i++)if(continuous && (ready&prior&(1<<i)))delta[i]=abs(raw[i]-prev[i]);
    for(int i=0;i<4;i++){
      int bit=1<<i, reason=0;
      if(sat&bit)reason=2;
      else if(!(ready&bit)){if(seen&bit)reason=1;}
      else{
        seen|=bit;
        if(!continuous||!(prior&bit)||delta[i])changed[i]=now;
        if(now-changed[i]>=3000)reason=4;
        int other=0;
        for(int j=0;j<4;j++)if(i!=j&&delta[j]>other)other=delta[j];
        if(delta[i]>=JUMP_RAW && delta[i]>3*other &&
           (abs(raw[i])*2<abs(prev[i]) || delta[i]>=400000))reason|=8;
        prev[i]=raw[i];
      }
      result|=reason<<(4*i);
    }
    previousMs=now;prior=ready&15;return result;
  }
} health;

uint16_t faults=0;
uint32_t alarmSeq=0;
uint8_t testPhase=0,proofNeeded=0,proofDone=0;
int baseline[4]={};
uint32_t proofTime=0;
uint8_t channelsWithFault(){
  uint8_t bits=0;
  for(int i=0;i<4;i++)if((faults>>(4*i))&15)bits|=1<<i;
  return bits;
}
void saveFaults(){
  if(!storageOK || nvs.putUShort("alarm",faults)!=sizeof(faults))
    Serial.println("Alarm hanya tersimpan di RAM. Periksa NVS.");
}
void latchFault(uint16_t code,uint32_t seq){
  if(!code)return;
  if(!faults)alarmSeq=seq;
  if((faults|code)!=faults){
    faults|=code;saveFaults();
    Serial.printf("ALARM LC # %lu kode 0x%04X\n",(unsigned long)seq,faults);
  }
  if(testPhase && (code&0x7777)){testPhase=0;proofDone=0;}
}


// Peringatan saja. Dua jendela 40 frame dengan respons kecil dan dua kanal aktif.
struct WeakResponse {
  int lo[4]={},hi[4]={};
  uint8_t n=0,previous=0,weak=0;
  void update(const int *raw,uint8_t mask){
    if((mask&15)!=15){n=previous=weak=0;return;}
    int active=0;
    uint8_t quiet=0;
    for(int i=0;i<4;i++){
      if(!n||raw[i]<lo[i])lo[i]=raw[i];
      if(!n||raw[i]>hi[i])hi[i]=raw[i];
      if(hi[i]-lo[i]>25000)active++;
      if(hi[i]-lo[i]<1200)quiet|=1<<i;
    }
    if(++n>=40){
      if(active<2)quiet=0;
      weak=quiet&previous;previous=quiet;n=0;
    }
  }
} responseWatch;


struct Window {
  int v[18]={},n=0,idx=0,raw=0;
  uint32_t last=0;
  bool sat=false;
  void clear(){n=idx=0;}
  void add(int a){
    if(millis()-last>350)clear();
    last=millis();raw=a;sat=false;
    v[idx]=a;idx=(idx+1)%18;if(n<18)n++;
  }
  bool ready(){return n>=6 && millis()-last<350;}
  float mean(){
    if(!n)return 0;
    int lo=v[0],hi=lo;int64_t sum=0;
    for(int i=0;i<n;i++){lo=min(lo,v[i]);hi=max(hi,v[i]);sum+=v[i];}
    return n>2?float(sum-hi-lo)/(n-2):float(sum)/n;
  }
  int span(){
    int lo=v[0],hi=lo;
    for(int i=1;i<n;i++){lo=min(lo,v[i]);hi=max(hi,v[i]);}
    return hi-lo;
  }
} lc[4],dist[3];
portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
void readCells(){
  for(int i=0;i<4;i++){
    static uint32_t poll[4]={};
    if(millis()-poll[i]<3)continue;
    poll[i]=millis();
    if(digitalRead(DT[i]))continue;
    uint32_t a=0;
    portENTER_CRITICAL(&mux);
    for(int b=0;b<25;b++){
      digitalWrite(CK[i],HIGH);delayMicroseconds(1);
      if(b<24)a=(a<<1)|digitalRead(DT[i]);
      digitalWrite(CK[i],LOW);delayMicroseconds(1);
    }
    bool released=digitalRead(DT[i]);
    portEXIT_CRITICAL(&mux);
    if(!released){lc[i].clear();continue;}
    int value=int(a^0x800000U)-0x800000;
    if(abs(value)>=8388000){
      lc[i].clear();lc[i].sat=true;lc[i].raw=value;lc[i].last=millis();
    }else lc[i].add(value);
  }
}

// Biarkan XSHUT ditarik naik oleh breakout. Jangan drive HIGH ke pin 2,8 V.
void shut(int i){
  pinMode(XSHUT[i],OUTPUT);digitalWrite(XSHUT[i],LOW);
  live[i]=false;dist[i].clear();
}
bool ping(int addr){Wire.beginTransmission(addr);return Wire.endTransmission()==0;}
void initDistance(){
  for(int i=0;i<3;i++)shut(i);
  delay(12);
  if(ping(0x29)){Serial.println("Cek XSHUT: 0x29 masih aktif");return;}
  for(int i=0;i<3;i++){
    pinMode(XSHUT[i],INPUT);delay(12);
    VL53L0X &t=tof[i];t=VL53L0X();t.setTimeout(80);
    if(!ping(0x29)||t.readReg(0xC0)!=0xEE||!t.init()){shut(i);continue;}
    t.setAddress(0x30+i);
    if(!ping(0x30+i)||ping(0x29)){shut(i);continue;}
    live[i]=true;Serial.printf("VL%d OK 0x%02X\n",i+1,0x30+i);
  }
  for(int i=0;i<3;i++)if(live[i]){tof[i].startContinuous(65);lastFrame[i]=millis();}
}
void readDistance(){
  static uint32_t poll=0;
  if(millis()-poll<12)return;
  poll=millis();
  for(int i=0;i<3;i++)if(live[i]){
    VL53L0X &t=tof[i];int irq=t.readReg(0x13);
    if(t.last_status||millis()-lastFrame[i]>750){shut(i);continue;}
    if(!(irq&7))continue;
    int code=(t.readReg(0x14)>>3)&15;
    int range=t.readRangeContinuousMillimeters();
    lastFrame[i]=millis();
    if(t.timeoutOccurred()||t.last_status||code!=11||range<35||range>900)dist[i].clear();
    else dist[i].add(range);
  }
}
float kg[4],total,x,y,mm;
bool valid,occupied=false,warning,stable,position,slowLean=false;
uint32_t since=0;
String state,back;
void evaluate(){
  valid=cfg.calibrated;stable=true;warning=false;total=x=y=0;
  for(int i=0;i<4;i++){
    Window &w=lc[i];
    if(!w.ready())valid=false;
    if(!w.ready()||w.n<18||w.span()>3000)stable=false;
    kg[i]=(w.mean()-cfg.zero[i])*cfg.gain[i];
    total+=kg[i];
    if(cfg.calibrated && w.ready() && (kg[i]>=WARN_KG || kg[i]<-0.5f))warning=true;
  }
  mm=dist[0].mean();online=live[0]||live[1]||live[2];
  if(!valid || total<OFF_KG)occupied=false;
  else if(total>=ON_KG)occupied=true;
  position=occupied&&!warning;
  if(position){
    x=100*(kg[1]+kg[3]-kg[0]-kg[2])/total;
    y=100*(kg[0]+kg[1]-kg[2]-kg[3])/total;
  }
  if(stepNo)state="Kalibrasi papan";
  else if(warning)state="Periksa beban tiap titik";
  else if(!cfg.calibrated)state="Belum dikalibrasi";
  else if(!valid)state="Cek HX711";
  else if(!occupied)state=total<1?"Kosong":"Beban ringan";
  else {
    float dx=x-cfg.x0,dy=y-cfg.y0;
    state=dx>18?"Kanan":dx<-18?"Kiri":"";
    if(fabs(dy)>18){if(state.length())state+=" + ";state+=dy>0?"depan":"belakang";}
    if(!state.length())state=cfg.neutral?"Seimbang":"Tengah papan";
  }

  float fraction=0;int count=0,trained=0;
  for(int i=0;i<3;i++)if(cfg.lean[i]){
    trained++;
    if(dist[i].ready()){
      float q=(dist[i].mean()-cfg.upright[i])/(cfg.lean[i]-cfg.upright[i]);
      fraction+=constrain(q,-0.5f,1.5f);count++;
    }
  }
  if(!position||stepNo||!trained||count<min(2,trained)){
    since=0;slowLean=false;
    back=!online?"Sensor offline":!position||stepNo?"Menunggu beban":!trained?"Belum ada profil":"Jarak kurang";
  }else{
    fraction/=count;
    if(fraction<0.40f){since=0;slowLean=false;}
    if(fraction>=0.60f && !since)since=millis();
    if(since && millis()-since>=3000)slowLean=true;
    back=slowLean?"Mirip posisi bungkuk":since?"Menjauh…":fraction<-.5f?"Lebih dekat":"Dekat acuan tegak";
  }
}
// Setiap penempatan memberi persamaan sum(delta_raw[i]*gain[i]) = massa.
// Eliminasi Gauss-Jordan dengan pivot, cek dominasi sudut dan konsistensi.
bool solveBoard(){
  double a[4][5];memcpy(a,matrixLC,sizeof a);
  for(int c=0;c<4;c++){
    int p=c;
    for(int r=c+1;r<4;r++)if(fabs(a[r][c])>fabs(a[p][c]))p=r;
    if(fabs(a[p][c])<0.10*fabs(matrixLC[c][c]))return false;
    for(int k=0;k<5;k++){double t=a[c][k];a[c][k]=a[p][k];a[p][k]=t;}
    double div=a[c][c];for(int k=0;k<5;k++)a[c][k]/=div;
    for(int r=0;r<4;r++)if(r!=c){
      double f=a[r][c];for(int k=0;k<5;k++)a[r][k]-=f*a[c][k];
    }
  }
  for(int i=0;i<4;i++){
    draft.gain[i]=a[i][4];
    for(int r=0;r<4;r++){
      double part=matrixLC[r][i]*draft.gain[i]/known;
      if(!isfinite(part)||part<-.15||part>1.15||(r==i && part<.48))return false;
    }
  }
  draft.calibrated=true;return true;
}
void reply(int status,String msg){web.send(status,"text/plain; charset=utf-8",msg);}
void commitConfig(){
  if(!storageOK||nvs.putBytes("data",&draft,sizeof draft)!=sizeof draft)return reply(500,"Gagal menulis flash. Periksa NVS.");
  revision++;cfg=draft;stepNo=0;since=0;slowLean=false;occupied=false;
  reply(200,"Tersimpan di ESP32.");
}
void command(){
  evaluate();
  String op=web.arg("op");
  if(web.header("X-Kursi")!="1")return reply(403,"Gunakan dasbor.");
  if(op=="endTest"){
    testPhase=proofDone=0;return reply(200,"Uji dibatalkan. Alarm tetap tersimpan.");
  }
  if(op=="proof"||op=="checkPoint"||op=="finishProof"){
    if(stepNo||motor||!stable||millis()-proofTime<2200)
      return reply(409,"Butuh empat sinyal stabil. Tunggu 3 detik, lalu ulangi.");
    if(op=="proof"){
      proofNeeded=channelsWithFault();if(!proofNeeded)proofNeeded=15;
      for(int i=0;i<4;i++)baseline[i]=lroundf(lc[i].mean());
      proofDone=0;testPhase=1;proofTime=millis();
      return reply(200,"Nol uji tersimpan. Taruh benda di titik yang diminta.");
    }
    if(!testPhase)return reply(409,"Mulai dari papan kosong.");
    if((channelsWithFault()&~proofNeeded)!=0){
      testPhase=0;return reply(409,"Ada alarm baru. Ulangi uji dari kosong.");
    }
    int diff[4];
    for(int i=0;i<4;i++)diff[i]=abs((int)lroundf(lc[i].mean())-baseline[i]);
    if(op=="checkPoint"&&testPhase==1){
      int i=0;while(i<4 && (!(proofNeeded&(1<<i))||(proofDone&(1<<i))))i++;
      if(i>=4||diff[i]<PROOF_RAW||diff[i]<8*lc[i].span())
        return reply(409,"Respons terlalu kecil. Cek titik, kabel dan tumpuan.");
      for(int j=0;j<4;j++)if(diff[j]>diff[i])
        return reply(409,"Kanal lain lebih kuat. Periksa urutan dan posisi.");
      proofDone|=1<<i;proofTime=millis();
      if(proofDone==proofNeeded)testPhase=2;
      return reply(200,"Respons terukur. Ikuti langkah berikutnya.");
    }
    if(op!="finishProof"||testPhase!=2)return reply(409,"Ikuti urutan uji.");
    for(int i=0;i<4;i++)if(diff[i]>3000)return reply(409,"Belum kembali ke nol uji. Kosongkan dan cek tumpuan.");
    if(storageOK && nvs.putUShort("alarm",0)!=sizeof(uint16_t))
      return reply(500,"Penyimpanan gagal. Periksa NVS.");
    faults=0;alarmSeq=0;testPhase=proofDone=0;proofTime=millis();
    return reply(200,"Uji respons selesai. Pastikan kalibrasi masih sesuai.");
  }
  if((testPhase||faults)&&op!="cancel")return reply(409,"Selesaikan uji respons LC dahulu.");
  if(op=="motor"){
    if(stepNo||motor||!valid||warning||fabs(total)>1)return reply(409,"Kosongkan papan terkalibrasi dahulu.");
    motor=true;motorStart=millis();digitalWrite(MOTOR,HIGH);
    return reply(200,"Tes getar 250 ms.");
  }
  if(op=="cancel"){stepNo=0;return reply(200,"Sesi dibatalkan. Konfigurasi lama tetap berlaku.");}
  if(op=="reset"){draft=Config();commitConfig();return;}
  if(web.arg("step")!=String(stepNo)||millis()-actionTime<2500)return reply(409,"Tunggu 3 detik dan cek langkah aktif.");
  if(op=="offset" && !stepNo){
    int i=web.arg("vl").toInt()-1;
    float target=web.arg("target").toFloat();
    if(i<0||i>2||!(target>=70&&target<=600))return reply(400,"Isi jarak 70–600 mm.");
    if(!dist[i].ready()||dist[i].n<18||dist[i].span()>15)return reply(409,"Jarak belum stabil. Cek target dan sensor.");
    float bias=target-dist[i].mean();
    if(fabs(bias)>50)return reply(409,"Selisih >50 mm. Cek penggaris, sensor dan target.");
    draft=cfg;draft.bias[i]=bias;actionTime=millis();commitConfig();return;
  }
  if(!stable)return reply(409,"Semua HX711 harus aktif dan stabil. Tahan posisi 3 detik.");
  if(op=="start"){
    float mass=web.arg("mass").toFloat();
    if(!(mass>=1 && mass<=10))return reply(400,"Acuan harus 1–10 kg.");
    known=mass;draft=Config();memcpy(draft.bias,cfg.bias,sizeof cfg.bias);
    for(int i=0;i<4;i++)draft.zero[i]=lc[i].mean();
    stepNo=1;actionTime=millis();return reply(200,"Nol direkam. Pindahkan acuan sesuai urutan.");
  }
  if(stepNo){
    if(op!="corner"||stepNo>4)return reply(409,"Selesaikan atau batalkan sesi.");
    int r=stepNo-1;
    for(int i=0;i<4;i++)matrixLC[r][i]=lc[i].mean()-draft.zero[i];
    matrixLC[r][4]=known;
    double signal=fabs(matrixLC[r][r]);
    if(signal<5000||signal<8*lc[r].span())return reply(409,"Sinyal kurang. Cek beban, titik dan kestabilan.");
    for(int i=0;i<4;i++)if(i!=r && fabs(matrixLC[r][i])>signal)
      return reply(409,"Kanal lain lebih kuat. Cek urutan kabel dan posisi acuan.");
    actionTime=millis();
    if(stepNo<4){stepNo++;return reply(200,"Titik direkam. Pindahkan beban yang sama.");}
    if(!solveBoard()){stepNo=0;return reply(409,"Respons tidak konsisten. Cek tumpuan dan ulangi dari kosong.");}
    commitConfig();return;
  }
  if(!valid)return reply(409,"Kalibrasikan papan dulu.");
  draft=cfg;
  if(op=="tare"){
    for(int i=0;i<4;i++){
      if(fabs(kg[i])>0.5)return reply(409,"Selisih >0,5 kg per titik. Kosongkan atau kalibrasi ulang.");
      draft.zero[i]=lc[i].mean();
    }
  }else{
    if(!position)return reply(409,"Perlu beban duduk tanpa peringatan.");
    if(op=="neutral"){draft.x0=x;draft.y0=y;draft.neutral=true;for(int i=0;i<3;i++)draft.upright[i]=draft.lean[i]=0;}
    else{

      if(!cfg.neutral)return reply(409,"Rekam pusat dahulu.");
      int good=0;
      for(int i=0;i<3;i++){
        bool ok=dist[i].ready()&&dist[i].n==18&&dist[i].span()<=30;
        float v=dist[i].mean();
        draft.lean[i]=0;
        if(op=="up"){draft.upright[i]=ok?v:0;if(ok)good++;}
        if(op=="lean"&&ok&&cfg.upright[i]&&v>=cfg.upright[i]+40){draft.lean[i]=v;good++;}
      }
      if(!good)return reply(409,"Perlu satu jarak stabil. Rekam tegak dulu, lalu tambah jarak >=40 mm.");
    }
  }
  actionTime=millis();commitConfig();
}

const char PAGE[] PROGMEM=R"PAGE(
<!doctype html><html lang="id"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Kursi • Lab data</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#eff3f4;color:#112f39;font:15px/1.45 system-ui,sans-serif}main{max-width:1060px;margin:auto;padding:18px}
header,.row{display:flex;gap:10px;align-items:center;flex-wrap:wrap}header{justify-content:space-between;margin:6px 0 18px}
h1,h2,p{margin:0 0 10px}h1{font-size:25px;margin:0}h2{font-size:18px}small,label,.sub{font-size:13px;color:#486571}
section,details{background:white;border:1px solid #d7e2e4;border-radius:17px;padding:18px;margin-bottom:14px}
.grid,.fields,.stats{display:grid;gap:14px;grid-template-columns:1fr 1.1fr;align-items:start}.fields,.stats{grid-template-columns:1fr 1fr;gap:10px;margin-bottom:14px}
.stats b{display:block;font-size:22px;letter-spacing:-.6px}.stats div{min-width:0}
button,input,select{font:inherit;border:1px solid #bfced1;border-radius:9px;background:white;color:inherit;padding:10px;min-width:0}
button{font-weight:600;cursor:pointer}button:disabled{opacity:.43;cursor:default}input,select{display:block;width:100%;font-size:16px;margin-top:4px}
.primary{background:#00695e;color:white;border-color:#00695e;flex:1}.danger{color:#ad3725}
#seat{position:relative;aspect-ratio:1.36;background-color:#133943;background-image:linear-gradient(#ffffff0e 1px,transparent 1px),linear-gradient(90deg,#ffffff0e 1px,transparent 1px);background-size:10% 10%;border-radius:30px;color:white;margin:8px 0}
.cell{position:absolute;text-align:center;width:40%;padding:9px 0;border-radius:16px;background:#22515b;font-size:12px}.cell b{display:block;font-size:20px}
#dot{position:absolute;z-index:2;width:17px;height:17px;border:3px solid white;background:#ffae52;border-radius:50%;transform:translate(-50%,-50%);transition:.2s;box-shadow:0 0 0 5px #ffae5233}
.mid{text-align:center;font-size:11px;font-weight:700;letter-spacing:2px;color:#54747c}#net,#phase{padding:6px 10px;border-radius:9px;background:#dff4ed;font-size:13px}
#alert,.warn{color:#942f17;background:#fff0dc;padding:10px;border-radius:9px;margin:10px 0}summary{cursor:pointer;font-weight:700}details p{margin-top:12px}
canvas{width:100%;height:98px}#message{font-weight:600;color:#00594f;margin-top:10px}progress{width:100%;accent-color:#00786e}hr{border:0;border-top:1px solid #dce8eb;margin:16px 0}
@media(max-width:760px){.grid{display:block}main{padding:10px}section,details{padding:14px}.stats b{font-size:19px}.cell b{font-size:17px}}
#siren{position:sticky;top:4px;z-index:8;background:#931a2c;color:white;border-radius:12px;padding:13px;box-shadow:0 3px 12px #46112340;margin:8px 0;overflow-wrap:anywhere}
#siren button{color:#791021;padding:5px 10px}
#health{border-left:5px solid #00786e}#health.bad{border-left-color:#b32032}
#requireVL{display:inline;width:auto;accent-color:#00786e}#checkMsg{font-weight:600}
#distanceNotice{color:#99420c}#proofText{margin:8px 0}
</style>
<main><header><h1>Kursi <span style="color:#00786e">/ Lab data</span></h1><span id="net">Menghubungkan…</span></header>
<div id="caution" hidden role="status" style="position:sticky;top:0;z-index:7;background:#ffdf9f;color:#713909;padding:10px;border-radius:10px"></div>
<div id="siren" role="alert" hidden><b id="alarmTitle"></b> <span id="alarmText"></span> <button id="dismiss">Tutup</button></div>
<section id="health"><h2 id="healthTitle">Memeriksa sensor…</h2>
<div id="distanceNotice"></div>
<label><input id="requireVL" type="checkbox"> Wajib VL1–3 · hentikan jika jarak tidak lengkap selama 1 detik</label>
<div id="proofText" class="sub"></div>
<div class="row"><button id="proofBtn">Uji respons LC</button><button id="abortTest" hidden>Batalkan uji</button><button id="soundTest">Tes bunyi</button></div>
<div id="checkMsg" role="status"></div></section>
<div id="alert" hidden></div>
<div class="grid"><div>
<section><div class="stats"><div><small>Beban dudukan</small><b id="total">—</b></div><div><small>Jarak VL1 / 2 / 3</small><b id="mm">—</b></div></div>
<div class="sub" id="vl"></div><div class="mid">SANDARAN</div><div id="seat"><i id="dot" hidden></i></div><div class="mid">DEPAN · KIRI SESUAI ORANG DUDUK</div>
<hr><div class="stats"><div><small>Distribusi</small><b id="state">—</b></div><div><small>Perkiraan punggung</small><b id="back">—</b></div></div>
<small id="xy"></small><canvas id="plot" width="800" height="190"></canvas>
<small><b style="color:#00786e">━ Dudukan 0–80 kg</b>　<b style="color:#ad6020">━ VL1 tanpa koreksi 0–900 mm</b> · 100 sampel</small></section>
<details id="cal"><summary>Kalibrasi & profil duduk</summary>
<p class="warn">20 kg per titik termasuk papan. Empat titik tidak menjamin aman untuk orang 80 kg. Verifikasi struktur dan beban tiap titik sebelum uji manusia.</p>
<p>1. Pasang papan, tunggu stabil. Kosongkan, isi massa acuan yang sudah ditimbang, lalu mulai. Setiap berpindah, tunggu minimal 3 detik.</p>
<label>Acuan (kg)<input id="mass" type="number" step=".001" min="1" max="10" value="5"></label>
<p id="hint"></p><div class="row"><button class="primary" id="next"></button><button id="cancel" data-op="cancel">Batal</button></div>
<p>2. Uji acuan di tengah dan beberapa titik lain. Jika kosong bergeser sedikit, nolkan ulang.</p><button data-op="tare">Tare papan kosong</button>
<p>3. Koreksi jarak opsional. Hadapkan target datar tegak lurus, ukur dari muka sensor, tunggu stabil. Ulangi tiap VL.</p>
<div class="fields"><label>Sensor<select id="vlid"><option>1</option><option>2</option><option>3</option></select></label><label>Penggaris (mm)<input type="number" id="target" value="150" min="70" max="600"></label></div>
<button data-op="offset">Simpan koreksi</button><p id="bias" class="sub"></p>
<p>4. Opsional per peserta. Duduk tengah tegak, simpan pusat lalu jarak tegak. Condongkan badan sampai jarak bertambah ≥40 mm lalu simpan. Tahan tiap pose hingga stabil. Hanya sensor yang valid dan cukup berubah yang dipakai.</p>
<div class="row"><button data-op="neutral">Pusat</button><button data-op="up">Tegak</button><button data-op="lean">Bungkuk</button></div>
<p class="sub" id="refs"></p><button data-op="motor">Tes getar 250 ms</button> <button class="danger" data-op="reset">Reset kalibrasi</button><div id="message" role="status"></div></details>
</div><div>
<section><div class="row" style="justify-content:space-between"><h2>Rekam percobaan</h2><b id="phase">Siap</b></div>
<p class="sub">Label diisi pengamat. Gunakan kode anonim dan satu posisi per rekaman.</p>
<div class="fields" id="fields">
<label>ID peserta<input id="pid" placeholder="P001" maxlength="24"></label><label>Sesi<input id="sess" value="S01" maxlength="24"></label>
<label>Jenis kelamin (opsional)<select id="sex"><option value="">Tidak dicatat</option><option>Perempuan</option><option>Laki-laki</option><option>Lainnya</option></select></label>
<label>Massa tubuh (kg, opsional)<input id="weight" type="number" min="1" max="300" step=".1"></label>
<label>Posisi duduk<select id="pose"><option value="">Pilih posisi…</option><option>tengah</option><option>depan</option><option>belakang</option><option>kanan</option><option>kiri</option><option>atas</option><option>kosong</option><option>berdiri</option><option>transisi</option><option>lainnya</option></select></label>
<label>Punggung<select id="spine"><option>tidak_dicatat</option><option>tegak</option><option>bungkuk</option><option>bersandar</option><option>miring</option></select></label>
<label>Aktivitas<input id="activity" placeholder="mis. memegang tas" maxlength="64"></label>
<label>Ulangan<input id="rep" type="number" value="1" min="1" max="999"></label>
<label>Durasi (detik, 0 manual)<input id="duration" type="number" value="15" min="0" max="600"></label>
<label>Persiapan (detik)<input id="delay" type="number" value="3" min="0" max="30"></label>
<label style="grid-column:1/-1">Catatan / definisi posisi<input id="note" maxlength="100" placeholder="Mis. atas = mulai mengangkat pinggul"></label>
</div><div class="row"><button id="record" class="primary">Mulai rekam</button></div>
<progress id="bar" value="0" max="1"></progress><div id="info" role="status">Target 10 Hz · waktu aktual dari ESP32</div>
<p class="sub">Biarkan tab aktif. Alarm LC menghentikan rekaman. Kolom jarak yang tidak valid dikosongkan. Mode mentah tersedia sebelum kalibrasi untuk uji alat.</p></section>
<section><h2>Arsip di browser ini</h2><p id="summary">Memuat…</p><div class="row"><button class="primary" id="csv">Unduh CSV</button><button id="undo">Hapus terakhir</button><button class="danger" id="clear">Hapus semua</button></div>
<p class="sub">Unduh setelah tiap sesi. Data tidak disalin ke cloud. Gunakan satu perangkat untuk merekam.</p></section>
</div></div></main>
<script>
const $=id=>document.getElementById(id),put=(id,v)=>$(id).textContent=v;
const corners=['depan kiri','depan kanan','belakang kiri','belakang kanan'];
for(let i=0;i<4;i++)$('seat').insertAdjacentHTML('afterbegin','<div id="c'+i+'" class="cell" style="left:'+(i%2?55:5)+'%;'+(i<2?'bottom':'top')+':6%"></div>');
let d,last,connected=false,history=[],db,archive=[],run=null,busy=false,seen=false;
function warn(s){$('alert').hidden=!s;put('alert',s)}
let audioCtx=null,stopNotice='',priorFault=0;
function enableSound(){
 try{audioCtx=audioCtx||new (window.AudioContext||window.webkitAudioContext)();if(audioCtx.state==='suspended')audioCtx.resume().catch(()=>{})}catch{}
}
function beep(){
 try{
 if(!audioCtx)return;
 for(let n=0;n<3;n++){
 let o=audioCtx.createOscillator(),v=audioCtx.createGain(),t=audioCtx.currentTime+.24*n;
 o.frequency.value=760+n*115;v.gain.value=.09;v.gain.exponentialRampToValueAtTime(.001,t+.19);
 o.connect(v);v.connect(audioCtx.destination);o.start(t);o.stop(t+.2)
 }
 }catch{}
}
function vlNames(m){return [0,1,2].filter(i=>m&(16<<i)).map(i=>'VL'+(i+1)).join(' / ')}
function describe(code){
 let out=[];
 for(let i=0;i<4;i++){
 let bits=(code>>(4*i))&15;
 if(bits)out.push('LC'+(i+1)+' ('+corners[i]+') · '+['sinyal putus','saturasi','raw tetap ≥3 detik','lonjakan raw'].filter((_,b)=>bits&(1<<b)).join(' + '));
 }
 return out.join(' | ')
}
function emergency(reason,seq){
 if(!run)return;
 run.stopSeq=seq;
 stopNotice=reason+' · #'+seq+'. '+(run.rows.length?'Rekaman parsial ditandai.':'Belum ada sampel.');
 beep();stop('Alarm: '+reason);
}
function weakNames(mask){return [0,1,2,3].filter(i=>mask&(1<<i)).map(i=>'LC'+(i+1)).join(' / ')}
function diagnostics(f){
 let weak=weakNames(d.weak||0);
 let notices=[];
 if(weak)notices.push('Respons kecil: '+weak+'. Cek tumpuan dan uji tiap titik setelah rekaman.');
 if(run && (f[2]&112)!=112)notices.push('Jarak tidak valid: '+vlNames((~f[2])&112)+(run.required?' - mode wajib':' - rekaman LC berlanjut'));
 if(run&&weak){if(!run.weak)beep();run.weak=(run.weak||0)|d.weak}
 $('caution').hidden=!!d.alarm||!!stopNotice||!notices.length;
 put('caution',notices.join(' '));
 let a=d.alarm||0,m=f[2],absent=vlNames((~m)&112);
 if(a&&!priorFault&&!stopNotice)beep();
 priorFault=a;
 $('siren').hidden=!a&&!stopNotice;
 $('dismiss').hidden=!!a;
 put('alarmTitle',stopNotice?'Rekaman dihentikan.':a?'Periksa sensor.':'');
 put('alarmText',(stopNotice||'')+(a&&!stopNotice.includes(describe(a))?' '+describe(a):'')+(a?' · Uji respons sebelum merekam lagi.':''));
 $('health').classList.toggle('bad',!!a);
 put('healthTitle',a?'Alarm · '+describe(a):d.test?'Uji respons aktif':(m&15)==15?'4 kanal LC mengirim data':'Menunggu '+[0,1,2,3].filter(i=>!(m&(1<<i))).map(i=>'LC'+(i+1)).join(', '));
 put('distanceNotice',absent?'Tanpa jarak valid: '+absent+($('requireVL').checked?' · mode wajib':' · mode opsional, data LC tetap direkam'):'VL1–3 mengirim data');
 let i=[0,1,2,3].find(i=>(d.needed&~d.done)&(1<<i));
 let point=i===undefined?'':('LC'+(i+1)+' · '+corners[i]);
 put('proofText',d.test==1?'Taruh benda acuan 1–2 kg tepat di atas '+point+'. Tunggu stabil 3 detik.':d.test==2?'Angkat benda. Kosongkan papan dan tunggu 3 detik.':(a?'Hentikan pembebanan dan periksa kabel serta tumpuan. ':'')+'Mulai uji dengan papan kosong dan stabil. Gunakan benda, bukan orang.');
 put('proofBtn',d.test==1?'Cek '+point:d.test==2?'Verifikasi kembali kosong':'Mulai uji respons LC');
 $('abortTest').hidden=!d.test;
}
$('proofBtn').onclick=()=>cmd(d.test==1?'checkPoint':d.test==2?'finishProof':'proof');
$('abortTest').onclick=()=>cmd('endTest');
$('dismiss').onclick=()=>{stopNotice='';diagnostics(last)};
$('soundTest').onclick=()=>{enableSound();beep()};
$('requireVL').onchange=()=>{if(last)diagnostics(last);lock()};


function render(f){
 diagnostics(f);
 let [seq,t,m,s,b]=f;
 put('net','Terhubung · #'+seq+' · '+(b&32?'stabil':'menunggu stabil'));
 put('total',b&1?f[17].toFixed(2)+' kg':'—');put('mm',[0,1,2].map(i=>m&(16<<i)?Math.round(f[21+2*i]+d.ref[8+i]):'–').join(' / ')+' mm');
 put('bias','Koreksi VL1 / 2 / 3 = '+d.ref.slice(8,11).join(' / ')+' mm');
 put('vl',[0,1,2].map(i=>'VL'+(i+1)+' '+(!(d.on>>i&1)?'offline':m&(16<<i)?'OK':'di luar rentang')).join(' · '));
 put('state',d.state);put('back',d.back);
 for(let i=0;i<4;i++){
 let c=$('c'+i),ok=m>>i&1,w=f[13+i];
 let fault=(d.alarm>>(4*i))&15;c.style.background=fault?'#a11826':!ok?'#883e31':!d.cal?'#26535e':w>=16||w<-.5?'#ac502e':'hsl(171,58%,'+(23+Math.max(0,w)*1.25)+'%)';
 c.innerHTML='LC'+(i+1)+' · '+corners[i]+'<b>'+(fault?'CEK LC'+(i+1):!ok?(s>>i&1?'Saturasi':'Cek DT'):d.cal?w.toFixed(2)+' kg':'RAW')+'</b>'+(ok?f[5+i]:'—');
 }
 let dot=$('dot');dot.hidden=!(b&2);dot.style.left=50+f[18]*.44+'%';dot.style.top=50+f[19]*.44+'%';
 put('xy',b&2?'X '+f[18]+'% (+ kanan) · Y '+f[19]+'% (+ depan)':'Titik oranye menunjukkan pusat beban saat duduk.');
 warn(b&4?'Hentikan pembebanan. Ada titik ≥16 kg atau pembacaan negatif besar.':(m&15)!=15?'Data HX711 belum lengkap. Periksa daya, kabel dan sinyal.':!d.cal?'Mode mentah. Kalibrasikan papan sebelum uji duduk.':!d.on?'VL53L0X tidak terdeteksi. Cek SDA 21 dan SCL 22.':'');
 if(!seen){$('cal').open=!d.cal||!!d.step;seen=true}
 put('next',d.step?'Rekam LC'+d.step:'Mulai dari kosong');
 $('cancel').hidden=!d.step;put('hint',d.step?'Taruh '+d.mass+' kg tepat di atas LC'+d.step+' · '+corners[d.step-1]+'.':d.cal?'Kalibrasi aktif. Mulai ulang akan mengganti profil setelah titik keempat.':'Belum ada kalibrasi.');
 put('refs',(d.neutral?'Pusat tersimpan':'Pusat belum disimpan')+' · Tegak / bungkuk (mm sebelum koreksi) '+[0,1,2].map(i=>'VL'+(i+1)+' '+(d.ref[2+i*2]||'–')+'/'+(d.ref[3+i*2]||'–')).join(' · '));
 let p=$('plot').getContext('2d');p.clearRect(0,0,800,190);
 for(let i=1;i<=4;i++){p.fillStyle='#e2eaec';p.fillRect(0,i*44,800,2)}
 for(let j=0;j<2;j++){p.strokeStyle=j?'#c27527':'#00786e';p.lineWidth=4;p.beginPath();let prev=false;
 history.forEach((a,i)=>{let ok=j?a[2]&16:a[4]&1;if(ok)p[prev?'lineTo':'moveTo']((100-history.length+i)*8,176-170*a[j?21:17]/(j?900:80));prev=ok});p.stroke()}
}
function lock(){
 document.querySelectorAll('#fields input,#fields select,#undo,#clear,#csv').forEach(e=>e.disabled=!!run||busy||!db);
 document.querySelectorAll('[data-op],#next,#mass').forEach(e=>e.disabled=!!run||busy||!connected);
 $('record').disabled=busy||!db||(!run&&(!connected||!!d?.step||!!d?.alarm||!!d?.test||!last||(last[2]&15)!=15||!!(last[4]&68)||($('requireVL').checked&&(last[2]&112)!=112)));
 $('requireVL').disabled=!!run;
 $('proofBtn').disabled=busy||!!run||!connected||!!d?.step;
 $('abortTest').disabled=busy||!!run||!connected;
 put('record',run?'Stop rekam':'Mulai rekam');
}
async function cmd(op){
 if(['start','tare','reset','neutral'].includes(op)&&!confirm(({start:'Papan kosong dan massa acuan sudah benar?',tare:'Papan benar-benar kosong?',reset:'Hapus seluruh kalibrasi ESP32?',neutral:'Ganti pusat dan hapus profil jarak lama?'})[op]))return;
 busy=true;lock();
 try{let r=await fetch('/cmd',{method:'POST',headers:{'X-Kursi':'1'},body:new URLSearchParams({op,vl:$('vlid').value,target:$('target').value,mass:$('mass').value,step:d.step})});let msg=await r.text();put('message',msg);put('checkMsg',msg)}catch{put('message','Gagal mengirim. Periksa sambungan.')}
 busy=false;lock()
}
$('next').onclick=()=>cmd(d.step?'corner':'start');
document.querySelectorAll('[data-op]').forEach(e=>e.onclick=()=>cmd(e.dataset.op));


const ids=['pid','sess','sex','weight','pose','spine','activity','rep','note'];
const columns='take_id,start_utc,participant,session,sex,body_kg,seat_label,back_label,activity,repeat,notes,boot_id,config_rev,calibrated,neutral_saved,x0_pct,y0_pct,up1_mm,lean1_mm,up2_mm,lean2_mm,up3_mm,lean3_mm,bias1_mm,bias2_mm,bias3_mm,zero1,k1,zero2,k2,zero3,k3,zero4,k4,seq,esp_ms,elapsed_ms,gap,valid_mask,sat_mask,flags,lc1_raw,lc2_raw,lc3_raw,lc4_raw,lc1_avg,lc2_avg,lc3_avg,lc4_avg,lc1_kg,lc2_kg,lc3_kg,lc4_kg,seat_kg,x_pct,y_pct,vl1_mm,vl1_avg,vl2_mm,vl2_avg,vl3_mm,vl3_avg,lc1_age,lc2_age,lc3_age,lc4_age,vl1_age,vl2_age,vl3_age,vl1_corrected_mm,vl2_corrected_mm,vl3_corrected_mm';
let openDB=indexedDB.open('kursiLab105',1);
openDB.onupgradeneeded=()=>openDB.result.createObjectStore('takes',{keyPath:'id'});
openDB.onerror=()=>put('summary','Penyimpanan tidak tersedia. Gunakan browser biasa.');
openDB.onsuccess=()=>{
 db=openDB.result;let q=db.transaction('takes').objectStore('takes').getAll();
 q.onsuccess=()=>{archive=q.result;summary();lock()}
};
function summary(){
 let a=archive.at(-1);
 put('summary',archive.length+' rekaman · '+archive.reduce((n,r)=>n+r.rows.length,0)+' sampel'+(a?' · terakhir '+a.meta[2]+' / '+a.meta[6]+' / #'+a.meta[9]:''))
}
function save(a){
 try{
 let tx=db.transaction('takes','readwrite');tx.objectStore('takes').put(a);
 tx.onabort=fail;
 }catch{fail()}
}
function fail(){run=null;lock();summary();put('phase','Gagal simpan');put('info','Segera unduh CSV sebelum menutup tab. Penyimpanan gagal.')}
function stop(reason){
 if(!run)return;
 let a=run;run=null;a.reason=reason+(a.weak?' - cek respons '+weakNames(a.weak):'');
 $('caution').hidden=true;
 if(a.rows.length){save(a);if(reason=='Selesai'||reason=='Dihentikan')$('rep').value=+$('rep').value+1}
 put('phase','Berhenti');put('info',reason+' · '+a.rows.length+' sampel · '+a.bad+' tidak lengkap · '+a.lost+' hilang');summary();lock()
}
$('record').onclick=()=>{
 if(run)return stop('Dihentikan');
 let vals=ids.map(i=>$(i).value.trim());
 if(!vals[0]||!vals[1]||!vals[4]||!vals[7]||!$('duration').value||!$('delay').value||!Array.from(document.querySelectorAll('#fields input')).every(e=>e.reportValidity()))return alert('Periksa ID, sesi, posisi, ulangan dan durasi.');
 if(['atas','lainnya'].includes(vals[4])&&!vals[8])return alert('Definisikan gerakan di catatan.');
 if(last[0]<d.seq)return alert('Tunggu sampai data tersusul.');
 if(last[4]&68)return alert('Cek peringatan atau motor.');
 if((!d.cal||last[2]!=127)&&!confirm('Kalibrasi atau sensor belum lengkap. Tetap rekam untuk pengujian alat?'))return;
 stopNotice="";
 if(d.alarm||d.test||(last[2]&15)!=15)return;
 enableSound();
 let id=Date.now();
 run={id,required:$('requireVL').checked,vlSince:null,vlMissing:0,reason:'Belum selesai',meta:[id,'',...vals,d.boot,d.rev,d.cal,d.neutral,...d.ref],rows:[],start:last[1]+Math.round(performance.now()-received)+1000*+$('delay').value,duration:1000*+$('duration').value,bad:0,lost:0,prev:last[0]};
 $('bar').value=0;lock();put('phase','Persiapan');put('info','Tahan posisi…')
};
function sample(f){
 let a=run;if(!a)return;
 if(d.boot!=a.meta[11]||d.rev!=a.meta[12]||d.step)return stop('ESP restart atau konfigurasi berubah');
 let [seq,t,m,s,b]=f;
 if(t>=a.start && a.duration && t-a.start>=a.duration)return stop('Selesai');
 if(d.weak){if(!a.weak)beep();a.weak=(a.weak||0)|d.weak}
 let fault=f[33]||0;
 if(fault||s||(m&15)!=15)return emergency(fault?describe(fault):'Data LC hilang / jenuh',seq);
 if(b&68)return emergency('Peringatan beban atau motor',seq);
 if((m&112)!=112){
   if(a.vlSince===null){a.vlSince=t;if(!a.vlMissing)beep()}
   a.vlMissing|=(~m)&112;
   if(a.required&&t-a.vlSince>=1000)return emergency('Jarak tidak valid ≥1 detik: '+vlNames(a.vlMissing),seq);
 }else a.vlSince=null;
 let elapsed=t-a.start;
 if(elapsed<0){a.prev=seq;put('phase','Siap '+Math.ceil(-elapsed/1000)+' dtk');return}

 if(!a.rows.length){a.meta[1]=new Date(Date.now()-(d.frames.at(-1)[1]-t)).toISOString();archive.push(a)}
 let gap=seq-a.prev-1;a.prev=seq;a.lost+=gap;
 let r=f.slice(0,33);
 for(let i=0;i<4;i++){
 if(!(m>>i&1))r[5+i]=r[9+i]=r[13+i]=r[26+i]='';
 if(!d.cal)r[13+i]='';
 }
 if(!(b&1))r[17]='';
 if(!(b&2))r[18]=r[19]='';
 for(let i=0;i<3;i++)if(!(m>>i&16))r[20+2*i]=r[21+2*i]=r[30+i]='';
 if(m!=127)a.bad++;
 for(let i=0;i<3;i++)r.push(r[21+2*i]===''?'':+(r[21+2*i]+d.ref[8+i]).toFixed(2));
 r.splice(2,0,elapsed,gap);a.rows.push(r);
 if(a.rows.length%10==1)save(a);
 put('phase','● Merekam');put('info',(elapsed/1000).toFixed(1)+' dtk · '+a.rows.length+' sampel · '+a.bad+' tidak lengkap · '+a.lost+' hilang');
 $('bar').value=a.duration?elapsed/a.duration:0;
}
window.addEventListener('pagehide',()=>{if(run?.rows.length)save(run)});
function remove(all){
 if(!archive.length||!confirm(all?'Hapus semua rekaman lokal?':'Hapus rekaman terakhir?'))return;
 let tx=db.transaction('takes','readwrite'),st=tx.objectStore('takes');
 if(all)st.clear();else st.delete(archive.at(-1).id);
 tx.oncomplete=()=>{if(all)archive=[];else archive.pop();summary()};tx.onabort=fail
}
$('undo').onclick=()=>remove(false);$('clear').onclick=()=>remove(true);
function escapeCSV(v){
 if(typeof v!='string')return v;
 if(/^[=+@-]/.test(v))v="'"+v;
 return '"'+v.replaceAll('"','""')+'"'
}
$('csv').onclick=()=>{
 if(!archive.length)return alert('Belum ada rekaman');
 let data=[columns+',take_status,stop_seq,vl_missing,vl_required\r\n'];
 for(let a of archive){let prefix=a.meta.map(escapeCSV).join(',')+',';data.push(a.rows.map(r=>prefix+r.join(',')+','+[a.reason||'Arsip lama',a.stopSeq||'',vlNames(a.vlMissing||0),a.required===undefined?'':+a.required].map(escapeCSV).join(',')+'\r\n').join(''))}
 let link=document.createElement('a');link.href=URL.createObjectURL(new Blob(data,{type:'text/csv;charset=utf-8'}));link.download='kursi_'+Date.now()+'.csv';link.click();setTimeout(()=>URL.revokeObjectURL(link.href),30000)
};
let received=0;
async function poll(){
 let fast=false;
 try{
 let ctl=new AbortController(),timeout=setTimeout(()=>ctl.abort(),3000);
 let response=await fetch('/data?after='+(last?.[0]||0)+'&boot='+(d?.boot??'-'),{signal:ctl.signal,cache:'no-store'});
 let next=await response.json();clearTimeout(timeout);
 if(d&&next.boot!=d.boot){history=[];last=null;stop('ESP restart')}
 d=next;connected=true;received=performance.now();
 for(let f of d.frames)if(!last||f[0]>last[0]){
 if(last&&last[1]>f[1])stop('Timer ESP kembali nol');
 last=f;history.push(f);if(history.length>100)history.shift();sample(f)
 }
 if(run&&d.alarm)emergency(describe(d.alarm),d.eventSeq||last[0]);
 if(run&&d.test)emergency('Uji sensor aktif',last[0]);
 render(last);fast=last[0]<d.seq;
 }catch(e){if(connected&&run)beep();connected=false;put('net','Terputus · mencoba lagi');warn('Tampilan terakhir dibekukan. Cek Wi-Fi lokal dan alamat ESP32.');console.error(e)}
 lock();setTimeout(poll,fast?10:300)
}
lock();poll();
</script></html>


)PAGE";
// Buffer melingkar sekitar 24 detik. Waktu milidetik sejak boot.
struct Frame{
  uint32_t seq,ms,age[7];
  int raw[4],range[3];
  float avg[4],kg[4],sum,x,y,mm[3];
  uint8_t mask,sat,flags;
  uint16_t fault;
};
const int CAP=240;
Frame ring[CAP];
uint32_t sequence=0,bootId;
void capture(){
  evaluate();
  Frame &f=ring[++sequence%CAP];f={};f.seq=sequence;f.ms=millis();
  for(int i=0;i<4;i++){
    f.raw[i]=lc[i].raw;f.avg[i]=lc[i].mean();f.kg[i]=kg[i];f.age[i]=f.ms-lc[i].last;
    if(lc[i].ready())f.mask|=1<<i;
    if(lc[i].sat&&f.age[i]<350)f.sat|=1<<i;
  }
  for(int i=0;i<3;i++){
    f.range[i]=dist[i].raw;f.mm[i]=dist[i].mean();f.age[4+i]=f.ms-dist[i].last;
    if(dist[i].ready())f.mask|=16<<i;
  }
  responseWatch.update(f.raw,f.mask);
  uint16_t code=health.check(f.raw,f.mask,f.sat,f.ms);
  // Jangan mengartikan perpindahan benda kalibrasi sebagai lonjakan sensor.
  if(testPhase||stepNo)code&=0x7777;
  latchFault(code,f.seq);f.fault=faults;
  if(faults){valid=false;position=occupied=slowLean=false;state="Periksa LC";back="Uji diperlukan";}
  f.sum=total;f.x=x;f.y=y;
  f.flags=(valid?1:0)|(position?2:0)|(warning?4:0)|(occupied?8:0)|(slowLean?16:0)|(stable?32:0)|(motor?64:0);
}
void data(){
  String j;j.reserve(8500);
  j="{\"boot\":"+String(bootId)+",\"rev\":"+String(revision)+",\"seq\":"+String(sequence)+",\"step\":"+String(stepNo);
  j+=",\"weak\":"+String(responseWatch.weak);
  j+=",\"alarm\":"+String(faults)+",\"eventSeq\":"+String(alarmSeq)+",\"test\":"+String(testPhase)+",\"needed\":"+String(proofNeeded)+",\"done\":"+String(proofDone);
  j+=",\"mass\":"+String(known,3)+",\"state\":\""+state+"\",\"back\":\""+back+"\",\"cal\":"+String(int(cfg.calibrated))+",\"neutral\":"+String(int(cfg.neutral));
  j+=",\"on\":"+String(live[0]+2*live[1]+4*live[2])+",\"ref\":["+String(cfg.x0)+","+String(cfg.y0);
  for(int i=0;i<3;i++)j+=","+String(cfg.upright[i])+","+String(cfg.lean[i]);
  for(int i=0;i<3;i++)j+=","+String(cfg.bias[i],2);
  for(int i=0;i<4;i++){j+=","+String(cfg.zero[i],2)+","+String(cfg.gain[i],11);}
  j+="],\"frames\":[";
  uint32_t after=strtoul(web.arg("after").c_str(),nullptr,10);
  uint32_t first=sequence;
  if(after<sequence && web.arg("boot")==String(bootId))first=max(after+1,sequence>=CAP?sequence-CAP+1:1U);
  for(uint32_t k=first;k<=sequence && k-first<20;k++){
    Frame &f=ring[k%CAP];if(k!=first)j+=",";
    j+="["+String(k)+","+String(f.ms)+","+String(f.mask)+","+String(f.sat)+","+String(f.flags);
    for(int i=0;i<4;i++)j+=","+String(f.raw[i]);
    for(int i=0;i<4;i++)j+=","+String(f.avg[i],1);
    for(int i=0;i<4;i++)j+=","+String(f.kg[i],4);
    j+=","+String(f.sum,4)+","+String(f.x)+","+String(f.y);
    for(int i=0;i<3;i++)j+=","+String(f.range[i])+","+String(f.mm[i],1);
    for(int i=0;i<7;i++)j+=","+String(f.age[i]);
    j+=","+String(f.fault)+"]";
  }
  j+="]}";web.sendHeader("Cache-Control","no-store");web.send(200,"application/json",j);
}
bool uploading=false,finished=false;
void setupOTA(){
  if(strlen(OTA_PASS)<12)return;
  ArduinoOTA.setHostname("kursipintar");ArduinoOTA.setPassword(OTA_PASS);ArduinoOTA.begin();
  web.on("/update",HTTP_GET,[](){
    if(!web.authenticate("admin",OTA_PASS))return web.requestAuthentication();
    web.send(200,"text/html","<form method=post enctype=multipart/form-data>Firmware aplikasi .bin <input type=file name=file required><button>Upload dan restart</button></form>");
  });
  web.on("/update",HTTP_POST,[](){
    if(!web.authenticate("admin",OTA_PASS))return web.requestAuthentication();
    if(!finished)return reply(400,"Upload gagal");
    reply(200,"OK, restart");delay(400);ESP.restart();
  },[](){
    HTTPUpload &u=web.upload();
    if(u.status==UPLOAD_FILE_START){
      finished=false;uploading=web.authenticate("admin",OTA_PASS)&&Update.begin(UPDATE_SIZE_UNKNOWN);
    }else if(uploading && u.status==UPLOAD_FILE_WRITE){
      if(Update.write(u.buf,u.currentSize)!=u.currentSize){Update.abort();uploading=false;}
    }else if(uploading && u.status==UPLOAD_FILE_END){finished=Update.end(true);uploading=false;}
    else if(uploading && u.status==UPLOAD_FILE_ABORTED){Update.abort();uploading=false;}
  });
}
bool dashboardLogin(){
  if(web.authenticate(DASH_USER,DASH_PASS))return true;
  web.requestAuthentication(DIGEST_AUTH,"Kursi Pintar");
  return false;
}
bool networkReady=false;
uint32_t lastRetry=0;
void serviceWifi(){
  static bool mdns=false;
  static IPAddress ip;
  if(WiFi.status()!=WL_CONNECTED || WiFi.localIP()==IPAddress(0,0,0,0)){
    if(networkReady){
      Serial.println("Wi-Fi terputus. Mencoba kembali...");
      networkReady=false;
      if(mdns){MDNS.end();mdns=false;}
    }
    if(millis()-lastRetry>=15000){
      lastRetry=millis();
      Serial.println("Mencoba kembali Wi-Fi lokal (2.4 GHz)");
      WiFi.reconnect();
    }
    return;
  }
  if(networkReady && ip==WiFi.localIP())return;
  ip=WiFi.localIP();
  if(mdns)MDNS.end();
  mdns=MDNS.begin(HOST);
  if(mdns){
    MDNS.addService("http","tcp",80);
    Serial.println("Dasbor http://kursipintar.local/");
  }
  Serial.print("Alamat IP dasbor http://");Serial.println(ip);
  static bool started=false;
  if(!started){ArduinoOTA.setMdnsEnabled(false);setupOTA();web.begin();started=true;}
  if(mdns && strlen(OTA_PASS)>=12)MDNS.enableArduino(3232,true);
  networkReady=true;
}
void setup(){
  Serial.begin(115200);pinMode(MOTOR,OUTPUT);digitalWrite(MOTOR,LOW);
  storageOK=nvs.begin("kursi105",false);
  if(storageOK)faults=nvs.getUShort("alarm",0);
  if(storageOK && nvs.getBytesLength("data")==sizeof cfg){
    nvs.getBytes("data",&draft,sizeof draft);if(draft.version==cfg.version)cfg=draft;
  }
  for(int i=0;i<4;i++){pinMode(DT[i],INPUT);pinMode(CK[i],OUTPUT);digitalWrite(CK[i],LOW);}
  Wire.begin(SDA_TOF,SCL_TOF);Wire.setTimeOut(25);initDistance();
  WiFi.persistent(false);
  WiFi.setHostname(HOST);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID,WIFI_PASS);
  Serial.println("Menghubungkan ke Wi-Fi lokal...");
  lastRetry=millis();bootId=esp_random();
  const char* headers[]={"X-Kursi"};web.collectHeaders(headers,1);
  web.on("/",HTTP_GET,[](){if(dashboardLogin())web.send_P(200,"text/html; charset=utf-8",PAGE);});
  web.on("/data",HTTP_GET,[](){if(dashboardLogin())data();});web.on("/cmd",HTTP_POST,[](){if(dashboardLogin())command();});
  capture();
}
void loop(){
  static uint32_t tick=0;
  if(motor && millis()-motorStart>=250){digitalWrite(MOTOR,LOW);motor=false;}
  readCells();readDistance();
  if(millis()-tick>=100){tick=millis();capture();
    if(sequence%20==0)Serial.printf("#%lu raw %d %d %d %d | %s | %s | mm %.0f\n",(unsigned long)sequence,lc[0].raw,lc[1].raw,lc[2].raw,lc[3].raw,state.c_str(),back.c_str(),mm);
  }
  if(!motor){
    serviceWifi();
    if(networkReady){
      web.handleClient();
      if(!motor && strlen(OTA_PASS)>=12)ArduinoOTA.handle();
    }
  }
  delay(1);
}

