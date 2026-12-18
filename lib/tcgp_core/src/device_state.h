// The device's top-level state machine, the pairing-slip (paper) policy, the
// button classifier and the LED status mapping - all pure and time-injected.
#pragma once
#include <stdint.h>

#include "backoff.h"
#include "protocol.h"

namespace tcgp {

enum class State {
  Boot,          // hardware init
  WifiSetup,     // captive portal open (no saved Wi-Fi, or it kept failing)
  WifiConnecting,
  Unpaired,      // Wi-Fi up, no credential, no live pairing: POST /pair next
  Pairing,       // have a device_secret: polling POST /token
  Paired,        // have a tcgp_ token: long-polling jobs
  Printing,      // downloading / printing a job
};

enum class Event {
  WifiUp,
  WifiDown,
  PortalOpened,
  CredentialLoaded,  // a stored token was found at boot
  PairStarted,       // POST /pair succeeded
  PairExpired,       // /token said 401: the server ended the pairing (the
                     // ONLY thing that does - never the device's own timer)
  NewCodeRequested,  // the button asked for a fresh code (current one nearly
                     // out of printable life): abandon it and pair again
  Approved,          // /token returned the token (stored)
  Unauthorized,      // a job route said 401: credential wiped
  JobClaimed,
  JobDone,           // acked (or abandoned) - back to polling
};

// Pure transition function. Events that make no sense in a state leave it
// unchanged. `hasCredential` matters only for WifiUp.
State transition(State s, Event e, bool hasCredential);

const char* stateName(State s);

// ---- /token poll decision ------------------------------------------------------
// What one POST /token answer means for a pairing in progress. Only the
// server ends a pairing: it re-arms the expiry when the user approves (the
// device's exchange window) and answers 401 once the pairing is dead, so the
// device keeps polling past its own countdown of `expires_in` - that local
// clock only decides whether the printed code is still worth showing or
// reprinting (PairSlipPolicy), never whether to give up.
enum class PairPoll {
  Wait,      // pending: poll again after `interval`
  Approved,  // a valid token came back: store it, go to Paired
  Restart,   // 401: the pairing is gone - start a new one
  Retry,     // network / 5xx / 429 / unparsable: back off, keep this pairing
};
// `parsed` = the 2xx body parsed into `info` (ignored for non-2xx).
PairPoll pairPollOutcome(HttpOutcome o, bool parsed, TokenStatus status);

// ---- paper policy for pairing slips ----------------------------------------
// The first code after boot (or after losing the credential) is printed
// automatically. Later codes (the server ends a pairing nobody approved and
// the device silently re-pairs) are printed only when the button asks - at most
// `maxAutoPrints` codes print by themselves, so an unattended printer never
// burns paper in a loop.
class PairSlipPolicy {
 public:
  explicit PairSlipPolicy(uint32_t maxAutoPrints = 1) : maxAuto_(maxAutoPrints) {}

  // A new pairing started (new code). Returns true if its slip should print now.
  bool onNewCode(uint32_t nowMs, uint32_t expiresInSec);
  // The user pressed the button while pairing. Returns what to do.
  enum class ButtonAction { PrintCurrent, PairThenPrint };
  ButtonAction onButton(uint32_t nowMs);
  // Call after the slip for the current code was printed. `byButton` = the
  // print was asked for (PrintCurrent / a pending request), not automatic.
  void markPrinted(bool byButton);
  // Forget everything (credential lost / factory reset): next code auto-prints.
  void reset();

  // Is there a printed code the user could still type in? (Local clock only:
  // drives the LED, never ends the pairing - see pairPollOutcome.)
  bool printedCodeLive(uint32_t nowMs) const;
  // Should the next new code be printed (a button asked for it)?
  bool printPending() const { return printPending_; }
  uint32_t autoPrints() const { return autoPrints_; }

 private:
  uint32_t maxAuto_;
  uint32_t autoPrints_ = 0;
  bool havePrinted_ = false;   // the current code has been printed
  bool printPending_ = false;  // button asked; print the next code
  uint32_t codeStartMs_ = 0;
  uint32_t codeTtlMs_ = 0;
};

// Minimum life a code must have left to be worth printing on a button press.
constexpr uint32_t kMinCodeLifeForPrintMs = 120000;

// ---- button -----------------------------------------------------------------
// Debounced classifier for one active-low button. Short press fires on
// release (held < long threshold). Long press fires once, while still held,
// when the hold reaches `longMs`.
class Button {
 public:
  enum class Ev { None, Short, Long };
  explicit Button(uint32_t debounceMs = 30, uint32_t longMs = 5000) : debounce_(debounceMs), long_(longMs) {}
  Ev update(bool pressed, uint32_t nowMs);
  bool held() const { return stable_; }
  uint32_t heldMs(uint32_t nowMs) const { return stable_ ? nowMs - pressStart_ : 0; }

 private:
  uint32_t debounce_, long_;
  bool raw_ = false, stable_ = false, longFired_ = false;
  uint32_t rawSince_ = 0, pressStart_ = 0;
};

// ---- LED --------------------------------------------------------------------
struct Rgb {
  uint8_t r, g, b;
  bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
};

struct LedInputs {
  State state = State::Boot;
  bool printedCodeLive = false;   // Pairing: a printed code is still valid
  bool backingOff = false;        // network/server trouble, retrying
  bool errorFlash = false;        // a recent job failed / out of memory
  uint32_t buttonHeldMs = 0;      // feedback while the button is held
  uint32_t nowMs = 0;
};

// Colour the single SK6812 should show right now (blink phases from nowMs).
// Brightness is kept low (thermal printer + LED share the 5 V rail, and it
// is a status light, not a lamp).
Rgb ledColor(const LedInputs& in);

}  // namespace tcgp
