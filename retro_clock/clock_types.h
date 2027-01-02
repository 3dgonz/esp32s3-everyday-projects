// Types shared by the sketch (in a header so the Arduino builder sees them before its prototypes).
#pragma once
#include <time.h>

struct Weather {
  bool valid = false;
  float temp = 0, wind = 0, hi = 0, lo = 0;
  int code = -1, rain = 0;
  bool day = true;
  int sunrise = 6 * 60, sunset = 20 * 60;   // minutes after local midnight
  time_t fetched = 0;
};

enum Icon { I_SUN, I_PARTLY, I_CLOUD, I_FOG, I_DRIZZLE, I_RAIN, I_SNOW, I_THUNDER };
enum Page { P_CLOCK, P_WEATHER, P_SCENE, P_FOCUS, PAGES };
