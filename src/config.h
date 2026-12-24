// Build-time configuration. Every value can be overridden with a -D flag in
// platformio.ini (build_flags). See README "Build flags".
#pragma once

#ifndef TCGP_FIRMWARE_VERSION
#define TCGP_FIRMWARE_VERSION "0.0.0-dev"
#endif

// Server used until the setup portal stores another one.
#ifndef TCGP_DEFAULT_SERVER
#define TCGP_DEFAULT_SERVER "https://tcglense.com"
#endif

// ---- ATOM Lite pins (M5Stack ATOM Lite docs) ---------------------------------
#ifndef PIN_BUTTON
#define PIN_BUTTON 39  // the button under the ATOM's top face, active low, external pull-up
#endif
#ifndef PIN_LED
#define PIN_LED 27  // one SK6812 RGB LED
#endif

// ---- ATOM Printer module UART (M5Stack ATOM Printer docs pin map) -------------
#ifndef PIN_PRINTER_TX
#define PIN_PRINTER_TX 23  // ESP32 TX -> printer RX
#endif
#ifndef PIN_PRINTER_RX
#define PIN_PRINTER_RX 33  // printer TX -> ESP32 RX
#endif
#ifndef PIN_PRINTER_CTS
#define PIN_PRINTER_CTS 19  // printer CTS ("busy") -> ESP32; only used with PRINTER_USE_CTS
#endif

// The module's documented default rate. Never change this one: it is what
// the module talks at out of the box.
#define PRINTER_DEFAULT_BAUD 9600

// Switch the module from 9600 to this rate at boot with its "set baud rate"
// command (115200 verified on ATOM Printer K118). Set to 0 to stay at 9600.
#ifndef PRINTER_FAST_BAUD
#define PRINTER_FAST_BAUD 115200
#endif

// Opt-in: honour the module's CTS line on GPIO19 (UART hardware flow
// control). The line is in M5Stack's pin map, its polarity/behaviour is not
// documented. UNTESTED - see README.
// #define PRINTER_USE_CTS 1

// ---- raster streaming / pacing ------------------------------------------------
#ifndef PRINTER_BAND_ROWS
#define PRINTER_BAND_ROWS 16  // rows per GS v 0 command (16 x 48 = 768 bytes)
#endif
#ifndef PRINTER_PRINT_ROWS_PER_SEC
#define PRINTER_PRINT_ROWS_PER_SEC 480  // rated 60 mm/s (480 dot rows/s)
#endif
#ifndef PRINTER_BAND_MARGIN_MS
#define PRINTER_BAND_MARGIN_MS 5
#endif
#ifndef PRINTER_FEED_LINES
#define PRINTER_FEED_LINES 4  // LFs after each copy so it clears the tear bar
#endif

// ---- behaviour ----------------------------------------------------------------
#ifndef PAIR_AUTO_PRINTS
#define PAIR_AUTO_PRINTS 1  // pairing slips printed without a button press, per boot/unpair
#endif
#ifndef WIFI_RETRY_BEFORE_PORTAL_MS
#define WIFI_RETRY_BEFORE_PORTAL_MS (3UL * 60UL * 1000UL)  // saved Wi-Fi failing this long -> open the portal
#endif
#ifndef WIFI_PORTAL_TIMEOUT_S
#define WIFI_PORTAL_TIMEOUT_S 300  // a portal opened for a failing saved network closes after this
#endif
#ifndef WATCHDOG_TIMEOUT_S
#define WATCHDOG_TIMEOUT_S 90  // > 25 s long-poll + 32 s read timeout + slack
#endif
#define NET_BACKOFF_BASE_MS 2000UL
#define NET_BACKOFF_CAP_MS (5UL * 60UL * 1000UL)
#define HTTP_TIMEOUT_MS 32000  // read timeout; exceeds 25 s long-poll, recovers within 60 s online window
#define HTTP_CONNECT_TIMEOUT_MS 10000
