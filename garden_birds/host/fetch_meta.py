# List research-grade NZ iNaturalist observations with sounds for each species.
import json, time, urllib.parse, urllib.request, sys
SPECIES = ["Prosthemadera novaeseelandiae","Anthornis melanura","Rhipidura fuliginosa","Zosterops lateralis",
           "Gerygone igata","Ninox novaeseelandiae","Turdus merula","Turdus philomelos","Passer domesticus",
           "Fringilla coelebs","Sturnus vulgaris"]
out = {}
for sp in SPECIES:
    rows = []; page = 1
    while page <= 5:
        url = ("https://api.inaturalist.org/v1/observations?" + urllib.parse.urlencode({
            "taxon_name": sp, "place_id": 6803, "sounds": "true", "quality_grade": "research",
            "per_page": 200, "page": page, "order_by": "id"}))
        req = urllib.request.Request(url, headers={"User-Agent": "3dgo-article-research"})
        d = json.load(urllib.request.urlopen(req, timeout=60))
        for o in d["results"]:
            for s in o.get("sounds", []):
                rows.append({"obs": o["id"], "sound": s["id"], "url": s.get("file_url"),
                             "lic": s.get("license_code"), "user": o["user"]["login"],
                             "taxon": o["taxon"]["name"]})
        if page * 200 >= d["total_results"]: break
        page += 1; time.sleep(1.2)
    out[sp] = rows
    from collections import Counter
    print(sp, len(rows), dict(Counter(r["lic"] for r in rows)), flush=True)
    time.sleep(1.2)
json.dump(out, open(sys.argv[1], "w"), indent=0)
