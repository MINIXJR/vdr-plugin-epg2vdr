// Test of deviceinfo.c with simulated devices, see README
#include <vdr/device.h>
#include <vdr/dvbdevice.h>
#include <vdr/config.h>
#include <vdr/diseqc.h>
#include <vdr/channels.h>
#include <vdr/sources.h>
#include <vdr/sourceparams.h>
#include <vdr/menuitems.h>
#include "lib/epgservice.h"
#include <fstream>
#include "deviceinfo.h"
extern cDbDict dbDict;
const char* logPrefix = "t: ";
class Sat : public cDvbDevice { public: Sat(int n): cDvbDevice(90+n,0){}
 bool ProvidesTransponder(const cChannel* c) const override { return cSource::IsSat(c->Source()); }
 int NumProvidedSystems() const override { return 2; } cString DeviceName() const override { return "STV090x Multistandard"; } cString DeviceType() const override { return "DVB-S2"; } };
class Ip : public cDevice { public: bool ProvidesTransponder(const cChannel* c) const override { return cSource::IsType(c->Source(),'I'); }
 int NumProvidedSystems() const override { return 1; } cString DeviceName() const override { return "IPTV 0"; } cString DeviceType() const override { return "IPTV"; } };
class Out : public cDevice { public: int NumProvidedSystems() const override { return 0; } };
class Iptv : public cSourceParam { public: Iptv():cSourceParam('I',"IPTV"){} void SetData(cChannel*) override{} void GetData(cChannel*) override{} cOsdItem* GetOsdItem() override{return 0;} };
static std::set<std::string> ids;
static void step(cDeviceInfo& d, cDbConnection* c, const char* uuid, const char* what){ int r=d.update(c,uuid,ids); printf("## %s -> %s\n",what,r==success?"success":"fail"); fflush(stdout);
 char cmd[600]; snprintf(cmd,600,"mariadb --no-defaults -uroot -P33077 -h127.0.0.1 epg2vdr -t -e \"select device,name,type,bondgroup,updsp-inssp>0 upd from vdrdevices where vdruuid='%s' order by 1; select device,ifnull(bondkey,'NULL') k,count(*) n,count(distinct transponder) tp from vdrchannels where vdruuid='%s' group by 1,2 order by 1,2\"",uuid,uuid); system(cmd); }
int main(int argc,char** argv){ // uuid nsat channels
 const char* uuid=argv[1]; int n=atoi(argv[2]); SysLogLevel=0; cThread::SetMainThreadId(); new Iptv;
 if(n<0){ new Sat(0); new Ip; new Sat(1); new Sat(2);} for(int i=0;i<n;i++) new Sat(i); if(n>0) new Ip; new Out;
 { std::ifstream f("map.txt"); std::string l; while(getline(f,l)) ids.insert(l);} 
 Sources.Load("sources.conf",true,true); cChannels::Load(argv[3],false,true);
 cDbConnection::init(); cDbConnection::setHost("127.0.0.1"); cDbConnection::setPort(33077); cDbConnection::setName("epg2vdr"); cDbConnection::setUser("root"); cDbConnection::setPass(""); cDbConnection::setEncoding("utf8");
 if(dbDict.in(EPGDAT,ffEpg2Vdr)!=success) {puts("dict");return 1;}
 cDbConnection* c=new cDbConnection; c->attachConnection();
 if(argc>5 && !strcmp(argv[5],"RECONN")) { cDeviceInfo d; Setup.LnbSLOF=11700; Setup.DeviceBondings=argv[4]; d.takeSetup(); step(d,c,uuid,"before database restart"); system("bash \"$DBSH\" restart");
   Setup.DeviceBondings="0"; d.takeSetup(); step(d,c,uuid,"connection lost"); d.close(); delete c; c=new cDbConnection; c->attachConnection(); step(d,c,uuid,"after reconnect"); fflush(stdout); _exit(0); }
 {cDeviceInfo d; step(d,c,uuid,"without setup");
 Setup.DiSEqC=0; Setup.LnbSLOF=11700; Setup.DeviceBondings=argv[4]; d.takeSetup(); step(d,c,uuid,"first run");
 if(argc>5){ sleep(2);
  step(d,c,uuid,"unchanged"); { cDeviceInfo d2; d2.takeSetup(); step(d2,c,uuid,"after restart, unchanged"); }
  Setup.DeviceBondings="1 0 0"; d.takeSetup(); step(d,c,uuid,"only one device at the cable");
  Setup.DeviceBondings="1 1 1"; d.takeSetup(); step(d,c,uuid,"IPTV in the group by mistake");
  std::string x=*ids.begin(); ids.erase(ids.begin()); step(d,c,uuid,"one channel less");
  system("mariadb --no-defaults -uroot -P33077 -h127.0.0.1 epg2vdr -e \"create trigger t before insert on vdrchannels for each row signal sqlstate '45000'\"");
  ids.insert(x); Setup.DeviceBondings="0"; d.takeSetup(); step(d,c,uuid,"write error: all unchanged");
  system("mariadb --no-defaults -uroot -P33077 -h127.0.0.1 epg2vdr -e \"drop trigger t\""); step(d,c,uuid,"afterwards");
  { std::ofstream f("diseqc.conf"); f<<"S19.2E 11700 V 9750 t v W15 [E0 10 38 F0] W15 t\nS19.2E 99999 V 10600 t v W15 [E0 10 38 F1] W15 T\nS19.2E 11700 H 9750 t V W15 [E0 10 38 F2] W15 t\nS19.2E 99999 H 10600 t V W15 [E0 10 38 F3] W15 T\n"; }
  Diseqcs.Load("diseqc.conf",true,true); Setup.DiSEqC=1; Setup.DeviceBondings="1 1 0"; d.takeSetup(); step(d,c,uuid,"DiSEqC"); }
 }
 fflush(stdout); _exit(0); }
