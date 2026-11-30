#include <cstdio>
#include <set>
#include <vector>
#include "IRac.h"
#include "IRsend_test.h"
#include "ir_Airton.h"
#include "ir_Airwell.h"
#include "ir_Amcor.h"
#include "ir_Argo.h"
#include "ir_Bosch.h"
#include "ir_Carrier.h"
#include "ir_Coolix.h"
#include "ir_Corona.h"
#include "ir_Daikin.h"
#include "ir_Delonghi.h"
#include "ir_Ecoclim.h"
#include "ir_Electra.h"
#include "ir_Eurom.h"
#include "ir_Fujitsu.h"
#include "ir_Goodweather.h"
#include "ir_Gree.h"
#include "ir_Haier.h"
#include "ir_Hitachi.h"
#include "ir_Kelon.h"
#include "ir_Kelvinator.h"
#include "ir_LG.h"
#include "ir_Magiquest.h"
#include "ir_Midea.h"
#include "ir_Mirage.h"
#include "ir_Mitsubishi.h"
#include "ir_MitsubishiHeavy.h"
#include "ir_NEC.h"
#include "ir_Neoclima.h"
#include "ir_Panasonic.h"
#include "ir_Rhoss.h"
#include "ir_Samsung.h"
#include "ir_Sanyo.h"
#include "ir_Sharp.h"
#include "ir_Tcl.h"
#include "ir_Technibel.h"
#include "ir_Teco.h"
#include "ir_Toshiba.h"
#include "ir_Transcold.h"
#include "ir_Trotec.h"
#include "ir_Truma.h"
#include "ir_Vestel.h"
#include "ir_Voltas.h"
#include "ir_Whirlpool.h"
#include "ir_York.h"
template<class A> void run(const char* n){
  for(int t=16;t<=30;t++){
    A ac(0); ac.begin();
    if constexpr(requires{ac.stateReset();}) ac.stateReset();
    if constexpr(requires{ac.setPower(true);}) ac.setPower(true); else if constexpr(requires{ac.on();}) ac.on();
    if constexpr(requires{ac.setMode(ac.convertMode(stdAc::opmode_t::kCool));}) ac.setMode(ac.convertMode(stdAc::opmode_t::kCool));
    if constexpr(requires{ac.setTemp(t);}) ac.setTemp(t); else {printf("%s NOTEMP\n",n);return;}
    if constexpr(requires{ac.getTemp();}) { if((int)ac.getTemp()!=t) continue; }
    ac._irsend.reset();
    if constexpr(requires{ac.send(0);}) ac.send(0); else ac.send();
    printf("%s %d",n,t);
    for(int i=0;i<=ac._irsend.last;i++) printf(" %u",(unsigned)ac._irsend.output[i]);
    printf("\n");
  }
}
int main(){
 run<IRAirtonAc>("IRAirtonAc");
 run<IRAirwellAc>("IRAirwellAc");
 run<IRAmcorAc>("IRAmcorAc");
 run<IRBosch144AC>("IRBosch144AC");
 run<IRCarrierAc64>("IRCarrierAc64");
 run<IRCoolixAC>("IRCoolixAC");
 run<IRCoronaAc>("IRCoronaAc");
 run<IRDaikin128>("IRDaikin128");
 run<IRDaikin152>("IRDaikin152");
 run<IRDaikin160>("IRDaikin160");
 run<IRDaikin176>("IRDaikin176");
 run<IRDaikin2>("IRDaikin2");
 run<IRDaikin216>("IRDaikin216");
 run<IRDaikin64>("IRDaikin64");
 run<IRDaikinESP>("IRDaikinESP");
 run<IRDelonghiAc>("IRDelonghiAc");
 run<IREcoclimAc>("IREcoclimAc");
 run<IRElectraAc>("IRElectraAc");
 run<IREuromAc>("IREuromAc");
 run<IRFujitsuAC>("IRFujitsuAC");
 run<IRGoodweatherAc>("IRGoodweatherAc");
 run<IRGreeAC>("IRGreeAC");
 run<IRHaierAC>("IRHaierAC");
 run<IRHaierAC160>("IRHaierAC160");
 run<IRHaierAC176>("IRHaierAC176");
 run<IRHaierACYRW02>("IRHaierACYRW02");
 run<IRHitachiAc>("IRHitachiAc");
 run<IRHitachiAc1>("IRHitachiAc1");
 run<IRHitachiAc264>("IRHitachiAc264");
 run<IRHitachiAc296>("IRHitachiAc296");
 run<IRHitachiAc3>("IRHitachiAc3");
 run<IRHitachiAc344>("IRHitachiAc344");
 run<IRHitachiAc424>("IRHitachiAc424");
 run<IRKelon168Ac>("IRKelon168Ac");
 run<IRKelvinatorAC>("IRKelvinatorAC");
 run<IRLgAc>("IRLgAc");
 run<IRMideaAC>("IRMideaAC");
 run<IRMirageAc>("IRMirageAc");
 run<IRMitsubishi112>("IRMitsubishi112");
 run<IRMitsubishi136>("IRMitsubishi136");
 run<IRMitsubishiAC>("IRMitsubishiAC");
 run<IRMitsubishiHeavy152Ac>("IRMitsubishiHeavy152Ac");
 run<IRMitsubishiHeavy88Ac>("IRMitsubishiHeavy88Ac");
 run<IRNeoclimaAc>("IRNeoclimaAc");
 run<IRPanasonicAc>("IRPanasonicAc");
 run<IRPanasonicAc32>("IRPanasonicAc32");
 run<IRRhossAc>("IRRhossAc");
 run<IRSamsungAc>("IRSamsungAc");
 run<IRSanyoAc>("IRSanyoAc");
 run<IRSanyoAc88>("IRSanyoAc88");
 run<IRSharpAc>("IRSharpAc");
 run<IRTcl112Ac>("IRTcl112Ac");
 run<IRTechnibelAc>("IRTechnibelAc");
 run<IRTecoAc>("IRTecoAc");
 run<IRToshibaAC>("IRToshibaAC");
 run<IRTranscoldAc>("IRTranscoldAc");
 run<IRTrotec3550>("IRTrotec3550");
 run<IRTrotecESP>("IRTrotecESP");
 run<IRVestelAc>("IRVestelAc");
 run<IRVoltas>("IRVoltas");
 run<IRWhirlpoolAc>("IRWhirlpoolAc");
 run<IRYorkAc>("IRYorkAc");
}
