// Broken replies, missing fields, a full list, the 180 degree line and the prediction rule. Every line should say ok.
#include "../plane_logic.h"
#include <stdio.h>
#include <string>
using namespace planes;
Plane out[MAX_PLANES];
int parse(const std::string& s,double la=-36.85,double lo=174.76){JsonDocument f,d;makeFilter(f);if(deserializeJson(d,s,DeserializationOption::Filter(f)))return -99;return readPlanes(d,la,lo,out);}
#define OK(c) printf("%s  %s\n",(c)?"ok  ":"FAIL",#c)
int main(){
 OK(parse("{\"ac\":[]}")==0); OK(parse("{\"msg\":\"x\"}")==-1); OK(parse("[]")==-1); OK(parse("<html>")<0); OK(parse("{\"ac\":[{\"hex\":")==-99); OK(parse("")==-99);
 OK(parse("{\"ac\":null}")==-1);
 OK(parse("{\"ac\":[{\"hex\":\"c81e05\",\"lat\":-36.8,\"lon\":174.7,\"alt_baro\":\"ground\",\"alt_geom\":100}]}")==0);
 OK(parse("{\"ac\":[{\"hex\":\"c81e05\",\"lat\":-36.8,\"lon\":174.7}]}")==0);
 OK(parse("{\"ac\":[{\"hex\":\"~c81e05xxxxxx\",\"flight\":\"ABCDEFGHIJKLMNOP\",\"t\":\"LONGTYPE\",\"lat\":-36.8,\"lon\":174.7,\"alt_baro\":5000}]}")==1 && strlen(out[0].hex)==7 && strlen(out[0].call)==9 && strlen(out[0].type)==5);
 OK(parse("{\"ac\":[{\"lat\":-36.8,\"lon\":174.7,\"alt_baro\":5000,\"flight\":\"        \"}]}")==1 && out[0].call[0]==0 && out[0].hex[0]==0);
 float x,y; offsetKm(-44,179.9,-44,-179.9,x,y); OK(fabsf(x-16.02f)<0.1f); offsetKm(-44,-176.5,-44,179.5,x,y); OK(x<-300&&x>-330);
 std::string s="{\"ac\":["; for(int i=0;i<200;i++){char b[160];snprintf(b,160,"%s{\"hex\":\"%06x\",\"lat\":%f,\"lon\":174.76,\"alt_baro\":9000,\"gs\":0}",i?",":"",i,-36.85+0.002*(200-i));s+=b;} s+="]}";
 int n=parse(s); float far=0; for(int i=0;i<n;i++) far=fmaxf(far,hypotf(out[i].x,out[i].y)); OK(n==80 && far<0.002*80*111.2+0.01);
 // plane flying north at 0.2 km/s, 9 km up, starts 30 km south: 30 deg reached at 15.588 km -> 72.06 s
 Plane p={"a","b","c",0,-30,9,0,0.2f,0,0}; Pass r=predict(p,0,90,30); OK(r.in==73); OK(r.peakIn==90); OK(predict(p,0,60,30).in==-1); OK(predict(p,73,90,30).in==0);
 OK(!strcmp(compass(359),"north")&&!strcmp(compass(0),"north")&&!strcmp(compass(135),"south-east")&&!strcmp(compass(292),"west")&&!strcmp(compass(293),"north-west"));
 Plane q=p; q.y=-20; Plane two[2]={p,q}; OK(pick(two,2,0,90,30).index==1); q.y=-5; two[1]=q; OK(pick(two,2,0,90,30).index==1&&pick(two,2,0,90,30).pass.in==0);
 Plane d={"a","b","c",0,1,1,0,0,-0.1f,0}; OK(spotAt(d,60).alt==0); OK(pick(two,0,0,90,30).index==-1);
}
