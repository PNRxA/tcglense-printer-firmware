#include "printer_uart.h"

#include "config.h"
#include "escpos.h"
#include "protocol.h"

namespace tcgp {

void PrinterUart::write(const uint8_t* p, size_t n) { Serial2.write(p, n); }

void PrinterUart::drainRx() {
  // The module may send status bytes; we don't interpret them (undocumented),
  // just keep the RX buffer from filling.
  while (Serial2.available()) Serial2.read();
}

void PrinterUart::begin() {
  Serial2.begin(PRINTER_DEFAULT_BAUD, SERIAL_8N1, PIN_PRINTER_RX, PIN_PRINTER_TX);
  bool cts = false;
#if defined(PRINTER_USE_CTS) && PRINTER_USE_CTS
  // Only after begin(): in arduino-esp32 2.0.x the UART handle behind
  // setHwFlowCtrlMode() is NULL until begin() installs the driver, so calling
  // it earlier fails silently and flow control is never enabled.
  bool pinsOk = Serial2.setPins(PIN_PRINTER_RX, PIN_PRINTER_TX, PIN_PRINTER_CTS, -1);
  bool flowOk = pinsOk && Serial2.setHwFlowCtrlMode(UART_HW_FLOWCTRL_CTS);
  cts = pinsOk && flowOk;
  if (!cts)
    log_e("printer UART: CTS flow control requested but NOT enabled (setPins %s, setHwFlowCtrlMode %s)",
          pinsOk ? "ok" : "failed", pinsOk ? (flowOk ? "ok" : "failed") : "skipped");
#endif
  baud_ = PRINTER_DEFAULT_BAUD;
  delay(100);
  Bytes b;
  escInit(b);
#if defined(PRINTER_FAST_BAUD) && PRINTER_FAST_BAUD
  // Ask the module (still at 9600) to switch. We do this on EVERY boot, at
  // 9600, so a module that powers up at 9600 always follows us; see README
  // for UART recovery if reverting to a 9600-only build.
  escSetBaud(b, PRINTER_FAST_BAUD);
  write(b.data(), b.size());
  Serial2.flush();
  delay(100);
  Serial2.updateBaudRate(PRINTER_FAST_BAUD);
  baud_ = PRINTER_FAST_BAUD;
  delay(50);
  b.clear();
  escInit(b);
#endif
#if defined(PRINTER_HEAT_DOTS) && defined(PRINTER_HEAT_TIME) && defined(PRINTER_HEAT_INTERVAL)
  escHeat(b, PRINTER_HEAT_DOTS, PRINTER_HEAT_TIME, PRINTER_HEAT_INTERVAL);
#endif
  write(b.data(), b.size());
  Serial2.flush();
  drainRx();
  log_i("printer UART %u baud (cts=%s)", (unsigned)baud_, cts ? "on" : "off");
}

void PrinterUart::recoverDefaultBaud() {
  Serial2.updateBaudRate(115200);
  delay(50);
  Bytes b;
  escSetBaud(b, PRINTER_DEFAULT_BAUD);
  write(b.data(), b.size());
  Serial2.flush();
  delay(100);
  Serial2.updateBaudRate(PRINTER_DEFAULT_BAUD);
  baud_ = PRINTER_DEFAULT_BAUD;
  delay(50);
  b.clear();
  escInit(b);
  write(b.data(), b.size());
  Serial2.flush();
  log_w("printer UART recovery: asked the module to return to %d baud", PRINTER_DEFAULT_BAUD);
}

void PrinterUart::printRaster(const uint8_t* data, uint32_t height, uint32_t copies, void (*tick)()) {
  PacingConfig cfg;
  cfg.baud = baud_;
  cfg.rowsPerBand = PRINTER_BAND_ROWS;
  cfg.printRowsPerSec = PRINTER_PRINT_ROWS_PER_SEC;
  cfg.marginMs = PRINTER_BAND_MARGIN_MS;
  const uint32_t bands = bandCount(height, cfg);
  for (uint32_t copy = 0; copy < copies; copy++) {
    for (uint32_t i = 0; i < bands; i++) {
      Band band = planBand(height, i, kRowBytes, cfg);
      Bytes hdr;
      escRasterHeader(hdr, (uint16_t)kRowBytes, band.rows);
      write(hdr.data(), hdr.size());
      write(data + (size_t)band.firstRow * kRowBytes, band.dataBytes);
      Serial2.flush();  // wait until the band is on the wire...
      uint32_t until = millis() + band.waitAfterMs;
      while ((int32_t)(until - millis()) > 0) {  // ...then until the head printed it
        drainRx();
        if (tick) tick();
        delay(5);
      }
    }
    Bytes feed;
    escFeedLines(feed, PRINTER_FEED_LINES);
    write(feed.data(), feed.size());
    Serial2.flush();
    delay(PRINTER_FEED_LINES * 40);  // ~4 mm per line at 60 mm/s, generous
    if (tick) tick();
  }
}

}  // namespace tcgp
