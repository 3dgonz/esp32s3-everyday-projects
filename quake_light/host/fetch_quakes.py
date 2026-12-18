# Downloads New Zealand strong-motion recordings from GeoNet's FDSN service into quakes/.
# 150 random events of M4.3+ since 2022 (3 nearest stations and 4 others within 160 km), then
# every M5.3+ event of 2013 to 2021 (8 nearest stations). Needs numpy and obspy.
import io, math, os, random, urllib.request, concurrent.futures as cf
import numpy as np, obspy
from obspy import UTCDateTime as U

S = 'https://service.geonet.org.nz/fdsnws/'
AREA = '&maxdepth=60&minlatitude=-46.5&maxlatitude=-37&minlongitude=167&maxlongitude=178.6&format=text&eventtype=earthquake'
read = lambda u, data=None: urllib.request.urlopen(urllib.request.Request(u, data), timeout=90).read()

stations = {}
for line in read(S + 'station/1/query?network=NZ&channel=HN?,BN?&level=channel&format=text&endafter=2026-01-01').decode().splitlines():
    f = line.split('|')
    if line[0] == '#' or not f[14].startswith('200') or f[3][:2] != 'HN': continue
    stations.setdefault((f[1], f[2]), {})[f[3]] = (float(f[4]), float(f[5]), float(f[11]), U(f[15]), U(f[16].strip()) if f[16].strip() else U(2030, 1, 1))

def km(a, b, c, d):
    r = math.radians
    return 12742 * math.asin(math.sqrt(math.sin(r(c - a) / 2) ** 2 + math.cos(r(a)) * math.cos(r(c)) * math.sin(r(d - b) / 2) ** 2))

def events(q):
    e = [l.split('|') for l in read(S + 'event/1/query?' + q + AREA).decode().splitlines() if l[0] != '#']
    random.shuffle(e); return e

def save(e, near, others):
    t = U(e[1]); lat, lon, depth = map(float, e[2:5])
    c = sorted((km(lat, lon, *list(ch.values())[0][:2]), k) for k, ch in stations.items() if len(ch) >= 3 and list(ch.values())[0][3] < t < list(ch.values())[0][4])
    c = [x for x in c if x[0] < 160]
    pick = c[:near] + random.sample(c[near:], min(others, len(c[near:])))
    if not pick: return 0
    span = f'{(t - 75).strftime("%Y-%m-%dT%H:%M:%S")} {(t + 120).strftime("%Y-%m-%dT%H:%M:%S")}'
    try: s = obspy.read(io.BytesIO(read(S + 'dataselect/1/query', ''.join(f'NZ {k[0]} {k[1]} HN? {span}\n' for _, k in pick).encode())))
    except Exception: return 0
    n = 0
    for dist, k in pick:
        q = s.select(station=k[0], location=k[1]).copy(); q.merge(fill_value=None)
        if len(q) != 3: continue
        m = min(len(x.data) for x in q)
        if m < 190 * 200 or any(np.ma.is_masked(x.data) for x in q): continue
        x = np.array([tr.data[:m] / stations[k][tr.stats.channel][2] for tr in q], dtype='f4')      # m/s2
        np.savez(f'quakes/{e[0]}_{k[0]}_{k[1]}.npz', x=x, t0=q[0].stats.starttime.timestamp, ot=t.timestamp, dist=dist, dep=depth, mag=float(e[10]), chs=[tr.stats.channel for tr in q])
        n += 1
    return n

random.seed(7); os.makedirs('quakes', exist_ok=True)
with cf.ThreadPoolExecutor(8) as ex:
    print(sum(ex.map(lambda e: save(e, 3, 4), events('starttime=2022-01-01&endtime=2026-12-01&minmagnitude=4.3')[:150])), 'recent')
    print(sum(ex.map(lambda e: save(e, 8, 0), events('starttime=2013-01-01&endtime=2021-12-31&minmagnitude=5.3'))), 'stronger, older')
