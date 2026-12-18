#include "escpos.h"

namespace tcgp {

void escInit(Bytes& out) {
  out.push_back(0x1B);
  out.push_back(0x40);
}

void escRasterHeader(Bytes& out, uint16_t widthBytes, uint16_t rows) {
  const uint8_t h[] = {0x1D, 0x76, 0x30, 0x00, (uint8_t)(widthBytes & 0xFF), (uint8_t)(widthBytes >> 8),
                       (uint8_t)(rows & 0xFF), (uint8_t)(rows >> 8)};
  out.insert(out.end(), h, h + sizeof(h));
}

void escFeedLines(Bytes& out, uint8_t lines) {
  for (uint8_t i = 0; i < lines; i++) out.push_back(0x0A);
}

void escSetBaud(Bytes& out, uint32_t baud) {
  const uint8_t h[] = {0x1B, 0x23, 0x23, 0x53, 0x42, 0x44, 0x52};
  out.insert(out.end(), h, h + sizeof(h));
  for (int i = 0; i < 4; i++) out.push_back((uint8_t)(baud >> (8 * i)));
}

void escHeat(Bytes& out, uint8_t dots, uint8_t time, uint8_t interval) {
  const uint8_t h[] = {0x1B, 0x37, dots, time, interval};
  out.insert(out.end(), h, h + sizeof(h));
}

uint32_t uartMs(uint32_t bytes, uint32_t baud) {
  if (baud == 0) return 0;
  uint64_t bits = (uint64_t)bytes * 10;  // start + 8 data + stop
  return (uint32_t)((bits * 1000 + baud - 1) / baud);
}

uint32_t bandCount(uint32_t height, const PacingConfig& cfg) {
  if (cfg.rowsPerBand == 0) return 0;
  return (height + cfg.rowsPerBand - 1) / cfg.rowsPerBand;
}

Band planBand(uint32_t height, uint32_t index, uint32_t widthBytes, const PacingConfig& cfg) {
  Band b;
  uint32_t first = index * cfg.rowsPerBand;
  if (cfg.rowsPerBand == 0 || first >= height) return b;
  uint32_t rows = height - first;
  if (rows > cfg.rowsPerBand) rows = cfg.rowsPerBand;
  b.firstRow = (uint16_t)first;
  b.rows = (uint16_t)rows;
  b.dataBytes = rows * widthBytes;
  b.wireBytes = b.dataBytes + 8;
  b.txMs = uartMs(b.wireBytes, cfg.baud);
  uint32_t rps = cfg.printRowsPerSec ? cfg.printRowsPerSec : 1;
  b.printMs = (rows * 1000 + rps - 1) / rps;
  // The device drains its UART FIFO (flush) before this wait, so by then the
  // module holds at most this one band. Waiting for the head to print it
  // means the module never holds more than one band (+ the 8-byte header).
  b.waitAfterMs = b.printMs + cfg.marginMs;
  return b;
}

uint32_t estimatePrintMs(uint32_t height, uint32_t widthBytes, const PacingConfig& cfg) {
  uint32_t total = 0;
  uint32_t n = bandCount(height, cfg);
  for (uint32_t i = 0; i < n; i++) {
    Band b = planBand(height, i, widthBytes, cfg);
    total += b.txMs + b.waitAfterMs;
  }
  return total;
}

}  // namespace tcgp
