// Host build of the sketch's whole chain: sun position + KAN table, for comparing with pvlib.
// stdin: unix_mid_hour lat lon panel_az dni dhi t_air wind   stdout: zenith azimuth watts_of_220W_panel
#include <stdio.h>
#include "../sun_position.h"
#include "../kan_pv.h"
int main(void) {
  double t, lat, lon, paz, dni, dhi, ta, w;
  while (scanf("%lf %lf %lf %lf %lf %lf %lf %lf", &t, &lat, &lon, &paz, &dni, &dhi, &ta, &w) == 8) {
    SunPos s = sunPosition(t, lat, lon);
    printf("%.6f %.6f %.6f\n", s.zenith, s.azimuth, 220.0 * panelShare(dni, dhi, s.zenith, s.azimuth, paz, ta, w));
  }
  return 0;
}
