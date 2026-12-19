// too_big - a deliberate mistake. Works with PSRAM set to OPI, crashes with PSRAM disabled.
uint8_t *photo;

void clearPhoto() {
  for (int i = 0; i < 640 * 480; i++) photo[i] = 0;   // nobody checked that malloc worked
}

void setup() {
  Serial.begin(115200);
  Serial.println("\ntoo_big: starting");
  photo = (uint8_t *)malloc(640 * 480);               // 300 KB: needs the external PSRAM
  clearPhoto();
  Serial.println("READY");
}

void loop() { delay(1000); }
