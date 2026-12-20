// Runs the sketch's own tide_logic.h on a computer. Prints what it works out so check.py can compare.
//   check turns  a.csv b.csv          every turn as UTC seconds and height
//   check height a.csv b.csv < times  height at each UTC second given
//   check times  a.csv above|below level fromHour toHour < times   good times for 7 days, and the light
#include "../tide_logic.h"
#include <fstream>
#include <iostream>
#include <string>
using namespace std;
int main(int c, char** a) {
  setenv("TZ", "NZST-12NZDT,M9.5.0,M4.1.0/3", 1); tzset();
  vector<Turn> v; string mode = a[1], row; vector<string> rest;
  for (int i = 2; i < c; i++) {
    string f = a[i];
    if (f.size() > 4 && f.substr(f.size() - 4) == ".csv") { ifstream in(f); while (getline(in, row)) parseRow(row.c_str(), v); }
    else rest.push_back(f);
  }
  if (mode == "turns") for (auto& x : v) printf("%lld %.1f\n", (long long)x.t, x.h);
  long long t;
  if (mode == "height") while (cin >> t) printf("%.4f\n", heightAt(v, t));
  if (mode == "times") {
    Rule r{rest[0] == "above", stof(rest[1])};
    while (cin >> t) {
      auto w = goodTimes(v, r, t, 7, stoi(rest[2]), stoi(rest[3]));
      printf("%d", stateNow(w, t, segmentAt(v, t) >= 0));
      for (auto& x : w) printf(" %lld-%lld", (long long)x.from, (long long)x.to);
      puts("");
    }
  }
}
