// PhotoPainter firmware for the 4.2" black/white/red panel on Waveshare's
// e-Paper ESP8266 Driver Board. Sources are in src/; build with
//   nix develop .#esp8266 -c tools/build8266.sh
void app_setup(void);
void app_loop(void);

void setup() { app_setup(); }
void loop() { app_loop(); }
