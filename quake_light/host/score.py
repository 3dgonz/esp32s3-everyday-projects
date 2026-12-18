# Runs the board's detector over everything in quakes/, nz/ and fresh/ and prints the tables in README.md.
#   clang++ -std=c++17 -O2 core.cpp -o core && python3 score.py          Needs numpy and scipy.
import concurrent.futures as cf, datetime as D, glob, hashlib, math, multiprocessing as mp, os, subprocess, sys
import numpy as np
from scipy.signal import butter, lfilter, resample_poly

half = lambda s: 'held-out' if hashlib.md5(s.encode()).digest()[0] & 1 else 'tuning'     # by event, or by whole hour
def mmi(p): l = math.log10(p); return max(1, 1.7601 + 1.992 * l if l < 1.89137 else -1.9095 + 3.9322 * l)
SENSORS = {'none added': 0, 'LSM6DSOX': 75e-6, 'MPU-6050': 400e-6}                        # datasheet noise, g per root Hz
LP = butter(2, 44 / 100)

def background(p):                                # one hour -> stretches without gaps over a second, 125 -> 200 Hz
    d = np.load(p); t = d['t'].astype(float); x = d['x']; out = []
    if len(t) < 50: return out
    o = np.argsort(t, kind='stable'); t, x = t[o], x[o]; k = np.r_[True, np.diff(t) > 0.01]; t, x = t[k], x[k]
    cut = np.where(np.diff(t) > 1)[0] + 1
    for n, (a, b) in enumerate(zip(np.r_[0, cut], np.r_[cut, len(t)])):
        if (b - a) * 0.256 < 60: continue
        s = x[a:b].transpose(1, 0, 2).reshape(3, -1).astype(float)
        r = resample_poly(s - s.mean(1, keepdims=True), 8, 5, axis=1); f = f'tmp/bg_{os.path.basename(p)[:-4]}_{n}.f32'
        r.T.astype('f4').tofile(f)
        out.append(dict(file=f, hour=p, start=t[a], secs=(b - a) * 0.256, rms=float(r.std()), set='fresh' if p.startswith('fresh') else half(os.path.basename(p)[:13])))
    return out

def quake(job):                                   # recording + real background + simulated sensor noise
    i, p, pool = job; d = np.load(p); n = os.path.basename(p)[:-4]; x = d['x'].T * 100.0; x = x - x[:6000].mean(0)
    k = int((float(d['ot']) - float(d['t0'])) * 200); a = np.abs(x).max(1)
    if not np.isfinite(a).all() or a[k:].max() <= 0: return None
    pk, t, hyp = a[k:].max(), a[k:].argmax() / 200, math.hypot(d['dist'], d['dep'])
    if pk > 5 and (a[:k].max() > .25 * pk or t > hyp / 2.5 + 15 or t < hyp / 9): return None      # glitches, pile-ups
    h = half(n.split('_')[0]); rng = np.random.default_rng(i); b = pool[h][rng.integers(len(pool[h]))]
    y = np.fromfile(b, 'f4').reshape(-1, 3); x = x[:len(y)]; s = rng.integers(len(y) - len(x) + 1); z = x + y[s:s + len(x)]; files = {}
    for name, g in SENSORS.items():
        w = z + lfilter(*LP, rng.normal(0, g * 980.665 * 10, z.shape), axis=0) if g else z
        files[name] = f'tmp/q_{name.replace(" ", "")}_{n}.f32'; w.astype('f4').tofile(files[name])
    return dict(name=n, files=files, origin=k / 200, mag=float(d['mag']), km=float(d['dist']), mmi=mmi(np.abs(x[k:] - x[k:].mean(0)).max()), set=h)

def core(rules, files):
    parts = [files[i::8] for i in range(8)]; parts = [p for p in parts if p]
    with cf.ThreadPoolExecutor(8) as e: txt = list(e.map(lambda f: subprocess.run(['./core', rules, *f], capture_output=True, text=True, check=True).stdout, parts))
    return [l.split() for t in txt for l in t.splitlines()]

if __name__ == '__main__':
    os.makedirs('tmp', exist_ok=True)
    with mp.Pool(8) as P:
        bg = sum(P.map(background, sorted(glob.glob('nz/*.npz')) + sorted(glob.glob('fresh/*.npz'))), [])
        pool = {h: [b['file'] for b in bg if b['set'] == h and b['secs'] > 200 and b['rms'] < 0.6] for h in ('tuning', 'held-out')}
        qs = [q for q in P.map(quake, [(i, p, pool) for i, p in enumerate(sorted(glob.glob('quakes/*.npz')))]) if q]
    print(len(qs), 'quake recordings from', len({q['name'].split('_')[0] for q in qs}), 'events at', len({q['name'].split('_')[1] for q in qs}), 'stations')
    info = {b['file']: b for b in bg}
    for rules in ('paper', 'house'):
        rec = core(rules, list(info)); print('\nRULES:', rules)
        for s in ('tuning', 'held-out', 'fresh'):
            h = sum(b['secs'] for b in bg if b['set'] == s) / 3600; e = [r for r in rec if r[2] == '3' and info[r[0]]['set'] == s]
            print(f'  background, {s}: {h:.1f} h, {len(e)} called an earthquake, {len(e) / max(h, 1e-9):.2f} an hour')
            if rules == 'house':
                for r in e: print('      ', D.datetime.fromtimestamp(info[r[0]]['start'] + float(r[1]), D.timezone.utc).strftime('%F %T'), r[0], f'{float(r[5]):.1f} gal, up to a minute or two early where packets were lost')
        for name in SENSORS:
            for s in ('tuning', 'held-out'):
                Q = {q['files'][name]: q for q in qs if q['set'] == s}; got = {}; row = []
                for r in core(rules, list(Q)):
                    if r[2] == '3' and float(r[1]) + 10 > Q[r[0]]['origin']: got[r[0]] = max(got.get(r[0], 0), float(r[6]))
                for a, b in ((2, 3), (3, 4), (4, 5), (5, 6), (6, 12)): k = [f for f in Q if a <= Q[f]['mmi'] < b]; row.append(f'MMI {a}{"+" if b == 12 else "-" + str(b)}: {sum(f in got for f in k)}/{len(k)}')
                print(f'  quakes, {name}, {s}:', ', '.join(row))
                err = [abs(got[f] - Q[f]['mmi']) for f in got if Q[f]['mmi'] >= 4]
                print(f'      strength within half a step at MMI 4+: {sum(e <= .5 for e in err)}/{len(err)}')
                if rules == 'house' and name == 'none added': print('      missed at MMI 6+:', [(Q[f]['name'], f"M{Q[f]['mag']:.1f}", f"{Q[f]['km']:.0f} km") for f in Q if Q[f]['mmi'] >= 6 and f not in got])
