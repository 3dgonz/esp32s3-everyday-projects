# BirdNET 3.0 verifies each 3 s window (1 s stride), following Pyck et al. 2026:
# species if the recording's species scores >= 0.8 and highest among targets; noise if all targets < 0.1.
import birdnet, glob, os, sys, time
import pandas as pd
SP = {"tui":"Prosthemadera novaeseelandiae","bellbird":"Anthornis melanura","fantail":"Rhipidura fuliginosa",
      "silvereye":"Zosterops lateralis","grey_warbler":"Gerygone igata","morepork":"Ninox novaeseelandiae",
      "blackbird":"Turdus merula","song_thrush":"Turdus philomelos","house_sparrow":"Passer domesticus",
      "chaffinch":"Fringilla coelebs"}
if __name__ == "__main__":
    m = birdnet.load("acoustic", "3.0", "onnx")
    labels = [l for l in m.species_list] if hasattr(m, "species_list") else None
    keep = [l for l in labels if l.split("_")[0] in SP.values()]
    print("target labels:", keep, flush=True)
    files = sorted(glob.glob("wav/*/*.wav"))
    t = time.time()
    r = m.predict(files, segment_size_s=3.0, overlap_duration_s=2.0, top_k=None, default_confidence_threshold=0.0,
                  custom_species_list=keep, n_workers=4, show_stats="minimal")
    df = r.to_dataframe()
    print("predict s", round(time.time() - t), "rows", len(df), flush=True)
    df.to_parquet("birdnet_scores.parquet") if False else df.to_csv("birdnet_scores.csv.gz", index=False)
