#!/usr/bin/env python3
"""The paper's network (arXiv 2608.14698) against simpler ways to guess tomorrow's sunshine. Needs numpy.

  python3 compare_net.py auckland

Same shape and training recipe as the paper, but hourly steps instead of 15 minutes, so 72 inputs and 851
weights instead of 288 and 3,011. Trained on Dec 2024 - Nov 2025, tested on Dec 2025 - Nov 2026, daylight only.
"adapt" takes one gradient step a day (rate 0.001) as the paper's device does; "frozen" never changes.
"""
import json, sys
import numpy as np
from datetime import datetime, timezone
from get_data import CITIES, get

s = sys.argv[1]; lat, lon = CITIES[s]
q = dict(latitude=lat, longitude=lon, start_date="2024-11-25", end_date="2026-12-10", timezone="UTC")
sat = get("satellite-api", hourly="shortwave_radiation", models="satellite_radiation_seamless", **q)
pr = get("previous-runs-api", hourly="shortwave_radiation_previous_day1,shortwave_radiation_previous_day2,temperature_2m,relative_humidity_2m", **q)
arr = lambda x: np.array([np.nan if v is None else v for v in x], float)
y = arr(sat["shortwave_radiation"]); f1 = arr(pr["shortwave_radiation_previous_day1"]); f2 = arr(pr["shortwave_radiation_previous_day2"])
T = arr(pr["temperature_2m"]); H = arr(pr["relative_humidity_2m"])
t = [datetime.fromisoformat(x).replace(tzinfo=timezone.utc) for x in sat["time"]]
for i in range(1, len(y) - 1):                     # fill nights, and single missing hours
    if np.isnan(y[i]):
        if f1[i] == 0: y[i] = 0
        elif not np.isnan(y[i-1]) and not np.isnan(y[i+1]): y[i] = (y[i-1] + y[i+1]) / 2
isT = np.array([a >= datetime(2025, 12, 1, tzinfo=timezone.utc) for a in t]); n = len(y)
ok = ~np.isnan(y); daylight = f1 > 0
# climatology: training-year mean for hour-of-day (UTC) and +-15 days
doy=np.array([a.timetuple().tm_yday for a in t]); uh=np.array([a.hour for a in t])
clim=np.full(n,np.nan)
tr=(~isT)&ok
for h in range(24):
    idx=np.where(tr&(uh==h))[0]
    for i in np.where(uh==h)[0]:
        d=np.abs(doy[idx]-doy[i]); d=np.minimum(d,365-d); clim[i]=y[idx][d<=15].mean()
pers=np.full(n,np.nan); pers[24:]=y[:-24]
# network 72/10/10/1 as in paper at hourly steps
lo=np.array([np.nanmin(v[~isT]) for v in (T,H,y)]); hi=np.array([np.nanmax(v[~isT]) for v in (T,H,y)])
Z=np.stack([(v-a)/(b-a) for v,a,b in zip((T,H,y),lo,hi)],1)
win=np.array([i for i in range(23,n-24) if ok[i-23:i+1].all() and ok[i+24]])
X=np.stack([Z[i-23:i+1].ravel() for i in win]).astype(np.float32); Y=Z[win+24,2].astype(np.float32)
target=win+24; trn=np.where(~isT[target])[0]; 
def fwd(P,x):
    h1=np.tanh(x@P[0]+P[1]); h2=np.tanh(h1@P[2]+P[3]); return h1,h2,(h2@P[4]+P[5])[:,0]
def grad(P,x,yy):
    h1,h2,o=fwd(P,x); e=(2*(o-yy)/len(yy))[:,None]
    g4=h2.T@e; g5=e.sum(0); d2=(e@P[4].T)*(1-h2*h2); g2=h1.T@d2; g3=d2.sum(0); d1=(d2@P[2].T)*(1-h1*h1); return [x.T@d1,d1.sum(0),g2,g3,g4,g5]
def train(seed):
    r=np.random.default_rng(seed); g=lambda a,b:r.uniform(-1,1,(a,b)).astype(np.float32)*np.float32(np.sqrt(6/(a+b)))
    P=[g(72,10),np.zeros(10,'f'),g(10,10),np.zeros(10,'f'),g(10,1),np.zeros(1,'f')]
    k=int(len(trn)*.8); a,v=trn[:k],trn[k:]; m=[0*p for p in P]; q=[0*p for p in P]; st=0; best=(9,None); bad=0
    for ep in range(200):
        for b in np.array_split(r.permutation(a),len(a)//32):
            G=grad(P,X[b],Y[b]); st+=1
            for i,gg in enumerate(G):
                m[i]=.9*m[i]+.1*gg; q[i]=.999*q[i]+.001*gg*gg
                P[i]=P[i]-1e-3*(m[i]/(1-.9**st))/(np.sqrt(q[i]/(1-.999**st))+1e-7)
        l=((fwd(P,X[v])[2]-Y[v])**2).mean()
        if l<best[0]-1e-7: best=(l,[p.copy() for p in P]); bad=0
        else:
            bad+=1
            if bad>=10: break
    return best[1],ep
pos={w+24:j for j,w in enumerate(win)}
den=lambda o:np.clip(o,0,1)*(hi[2]-lo[2])+lo[2]
def run(P,eta):
    P=[p.copy() for p in P]; out=np.full(n,np.nan)
    for d0 in range(int(np.where(isT)[0][0]),n-24,24):
        js=[pos[i] for i in range(d0,d0+24) if i in pos]
        if not js: continue
        p=den(fwd(P,X[js])[2]); p[X[js][:,71]<=0]=0   # dark 24 h earlier -> dark
        out[win[js]+24]=p
        # learn from yesterday's finished day (targets already measured when next day's forecasts made)
        if eta:
            G=grad(P,X[js],Y[js]); P=[a-eta*b for a,b in zip(P,G)]
    return out
res={}; fro=[]; ada=[]
for seed in range(5):
    P,ep=train(seed); fro.append(run(P,0)); ada.append(run(P,1e-3))
ev=isT&ok&daylight&~np.isnan(pers)&~np.isnan(f1)&~np.isnan(fro[0])&~np.isnan(f2)
mae=lambda p:float(np.abs(p-y)[ev].mean())
res['site']=s; res['hours']=int(ev.sum()); res['mean']=float(y[ev].mean())
res['mae']={'clim':mae(clim),'pers':mae(pers),'nn_frozen':[mae(p) for p in fro],'nn_adapt':[mae(p) for p in ada],'f1':mae(f1),'f2':mae(f2)}
res['bias_f1']=float((f1-y)[ev].mean())
print(json.dumps(res))
