# Downloads hours of OpenEEW sensor data from its public bucket (CC BY-SA 4.0). Needs numpy.
#   fetch_background.py nz      both New Zealand sensors, everything (232 hours, about 2.4 GB)  -> nz/
#   fetch_background.py fresh   55 random hours from each of four other 125 Hz sensors         -> fresh/
import concurrent.futures as cf, json, os, random, re, sys, urllib.request
import numpy as np
B = 'https://grillo-openeew.s3.amazonaws.com/'

def get(u):
    for k in range(4):
        try: return urllib.request.urlopen(u, timeout=40).read()
        except Exception as e: err = e
    raise err

def ls(p):
    t = get(B + '?list-type=2&max-keys=1000&delimiter=/&prefix=' + p).decode()
    return re.findall(r'<CommonPrefixes><Prefix>(.*?)<', t), re.findall(r'<Key>(.*?)</Key>', t)

def hours(prefixes, levels):
    with cf.ThreadPoolExecutor(12) as e:
        for _ in range(levels): prefixes = sum((r[0] for r in e.map(ls, prefixes)), [])
    return prefixes

def save(job):
    h, folder = job; d = h.split('device_id=')[1]
    out = f"{folder}/{'_'.join(re.findall(r'=(\d+)', d))}_{d[:4]}.npz"
    if os.path.exists(out): return
    with cf.ThreadPoolExecutor(6) as e: blobs = list(e.map(lambda k: get(B + k), ls(h)[1]))
    T, X = [], []
    for l in b'\n'.join(blobs).decode().splitlines():
        try: d = json.loads(l)
        except ValueError: continue
        if d.get('sr') == 125 and len(d['x']) == len(d['y']) == len(d['z']) == 32: T.append(d.get('device_t') or 0); X.append([d['x'], d['y'], d['z']])
    np.savez(out, t=np.array(T), x=np.array(X, dtype='f4'))

if __name__ == '__main__':
    which = sys.argv[1]; os.makedirs(which, exist_ok=True); random.seed(11)
    if which == 'nz': jobs = hours(['records/country_code=nz/'], 5)
    else: jobs = sum((random.sample(h := hours([f'records/device_id={d}/'], 4), min(55, len(h))) for d in ('094330d18e77', '3ef3d787af85', 'd11199910e51', 'db0f06aa9270')), [])
    with cf.ProcessPoolExecutor(8) as e: list(e.map(save, [(h, which) for h in jobs]))
    print(len(jobs), 'hours')
