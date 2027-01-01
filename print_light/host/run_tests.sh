#!/bin/sh
# Builds and runs the desktop tests. ARDUINOJSON points at the library's src folder.
set -e
cd "$(dirname "$0")"
ARDUINOJSON=${ARDUINOJSON:-$HOME/Documents/Arduino/libraries/ArduinoJson/src}
c++ -std=c++17 -O1 -Wall -I"$ARDUINOJSON" -o test_state test_state.cpp
./test_state
