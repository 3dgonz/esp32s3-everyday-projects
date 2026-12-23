"""Download the REDD files used by train.py into data/.

These are the synchronised REDD tables (one row per reading, one column per
appliance meter plus "main") that Wu et al. published with their code at
github.com/wuhanstudio/nilm (docs/redd/, commit 8c5e90d). REDD itself is
Kolter & Johnson (2011), free for research use with a citation; the files are
not stored in this repository.
"""
import os
import urllib.request

BASE = "https://raw.githubusercontent.com/wuhanstudio/nilm/8c5e90df34236ba0afcc4ec46ac083d829de4d51/docs/redd/"
HERE = os.path.dirname(os.path.abspath(__file__))
os.makedirs(os.path.join(HERE, "data"), exist_ok=True)
for h in range(1, 7):
    name = f"building_{h}_combined.csv"
    dest = os.path.join(HERE, "data", name)
    if os.path.exists(dest):
        print("have", name)
        continue
    print("downloading", name)
    urllib.request.urlretrieve(BASE + name, dest)
