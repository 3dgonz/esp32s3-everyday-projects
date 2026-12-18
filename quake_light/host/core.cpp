// Runs the board's own detector over recordings and prints one line per 10-second record:
//   file  seconds  verdict  steadiness  bins  pga  mmi  low
// core paper|house <file>...     Each file is raw little-endian float32 x,y,z triples at 200 Hz, in gal.
#include "../quake_logic.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char** argv) {
  static quake::Detector d;
  if (argc < 3) return 2;
  const quake::Rules& rules = strcmp(argv[1], "paper") ? quake::HOUSE : quake::PAPER;
  for (int f = 2; f < argc; f++) {
    FILE* h = fopen(argv[f], "rb");
    if (!h) { perror(argv[f]); return 1; }
    d.begin(rules);
    float s[3]; long n = 0;
    while (fread(s, sizeof(float), 3, h) == 3) {
      n++;
      if (!d.push(s[0], s[1], s[2])) continue;
      const quake::Result& q = d.last;
      printf("%s %.3f %d %.5f %d %.5f %.2f %.5f\n", argv[f], (n - quake::RAW) / (double)quake::FS, q.verdict, q.steadiness, q.bins, q.pga, quake::mmi(q.pga), q.low);
    }
    fclose(h);
  }
}
