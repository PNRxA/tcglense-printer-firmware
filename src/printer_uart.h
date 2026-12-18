// UART link to the ATOM Printer module: init (baud strategy, optional CTS),
// and paced raster streaming.
#pragma once
#include <Arduino.h>

#include "raster.h"

namespace tcgp {

class PrinterUart {
 public:
  // Opens Serial2 at the module's default 9600 baud, sends ESC @, and - only
  // in a PRINTER_FAST_BAUD build - switches the module (and us) to the fast rate.
  void begin();
  // Recovery for a module left at 115200 by an earlier fast-baud build:
  // tell it (at 115200) to go back to 9600, then continue at 9600.
  void recoverDefaultBaud();
  // Print `height` rows of a 384-wide 1-bit raster, `copies` times, feeding
  // paper after each copy. `tick` is called between bands (watchdog/UI).
  void printRaster(const uint8_t* data, uint32_t height, uint32_t copies, void (*tick)());
  void printCanvas(const Canvas& c, void (*tick)()) { printRaster(c.bytes().data(), (uint32_t)c.height(), 1, tick); }
  uint32_t baud() const { return baud_; }

 private:
  void write(const uint8_t* p, size_t n);
  void drainRx();
  uint32_t baud_ = 0;
};

}  // namespace tcgp
