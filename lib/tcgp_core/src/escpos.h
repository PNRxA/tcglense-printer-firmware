// ESC/POS command bytes for the ATOM Printer module, and the band/pacing plan
// used to stream a raster to it without overrunning its receive buffer.
//
// Command sources: M5Stack's ATOM Printer docs command table and the
// m5stack/ATOM-PRINTER library (ATOM_PRINTER_CMD.h). Notes per command.
#pragma once
#include <stdint.h>

#include <vector>

namespace tcgp {

using Bytes = std::vector<uint8_t>;

// ESC @ - initialise (documented; used by the library's init()).
void escInit(Bytes& out);

// GS v 0 m xL xH yL yH - print a raster band, `widthBytes` x `rows`, mode 0
// (normal). The library and docs both use 0x1D 0x76 0x30; the library sends
// the mode byte, the docs' table omits it - standard ESC/POS has it, so we
// send it. `rows` must be 1..65535.
void escRasterHeader(Bytes& out, uint16_t widthBytes, uint16_t rows);

// LF x n - feed n text lines (what the library's newLine() sends).
void escFeedLines(Bytes& out, uint8_t lines);

// ESC # # S B D R + 4-byte little-endian baud - the module's own "set baud
// rate" command (docs table; 9600 = 80 25 00 00, 115200 = 00 C2 01 00).
// UNTESTED: whether it persists across power cycles is undocumented.
void escSetBaud(Bytes& out, uint32_t baud);

// ESC 7 n1 n2 n3 - heating dots / heating time / heating interval. Common on
// this class of module but NOT in M5Stack's command table: opt-in only.
void escHeat(Bytes& out, uint8_t dots, uint8_t time, uint8_t interval);

// ---- band planning / pacing -------------------------------------------------

struct PacingConfig {
  uint32_t baud = 9600;           // UART rate (8N1 => 10 bits per byte)
  uint16_t rowsPerBand = 16;      // rows per GS v 0 command
  uint32_t printRowsPerSec = 240; // assumed sustained head speed (rated 480 = 60 mm/s)
  uint32_t marginMs = 20;         // extra settle time per band
};

struct Band {
  uint16_t firstRow = 0;
  uint16_t rows = 0;
  uint32_t dataBytes = 0;   // rows * widthBytes
  uint32_t wireBytes = 0;   // header + data
  uint32_t txMs = 0;        // time on the wire at cfg.baud (rounded up)
  uint32_t printMs = 0;     // time the head needs for these rows (rounded up)
  uint32_t waitAfterMs = 0; // delay after the UART has drained this band
};

uint32_t bandCount(uint32_t height, const PacingConfig& cfg);
Band planBand(uint32_t height, uint32_t index, uint32_t widthBytes, const PacingConfig& cfg);
// Total time to stream + print `height` rows, one copy (for status/logging).
uint32_t estimatePrintMs(uint32_t height, uint32_t widthBytes, const PacingConfig& cfg);

// Milliseconds to clock `bytes` out at `baud` 8N1, rounded up.
uint32_t uartMs(uint32_t bytes, uint32_t baud);

}  // namespace tcgp
