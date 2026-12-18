#include "device_state.h"

namespace tcgp {

State transition(State s, Event e, bool hasCredential) {
  switch (e) {
    case Event::PortalOpened:
      return State::WifiSetup;
    case Event::WifiDown:
      // A job in flight is abandoned by the caller; pairing restarts later
      // only if the server says so (the device_secret stays valid 10 min).
      return s == State::Boot ? State::Boot : State::WifiConnecting;
    case Event::WifiUp:
      if (s == State::WifiSetup || s == State::WifiConnecting || s == State::Boot)
        return hasCredential ? State::Paired : State::Unpaired;
      return s;
    case Event::CredentialLoaded:
      return s;  // remembered by the caller; consulted at WifiUp
    case Event::PairStarted:
      return s == State::Unpaired ? State::Pairing : s;
    case Event::PairExpired:
    case Event::NewCodeRequested:
      return s == State::Pairing ? State::Unpaired : s;
    case Event::Approved:
      return s == State::Pairing ? State::Paired : s;
    case Event::Unauthorized:
      return (s == State::Paired || s == State::Printing) ? State::Unpaired : s;
    case Event::JobClaimed:
      return s == State::Paired ? State::Printing : s;
    case Event::JobDone:
      return s == State::Printing ? State::Paired : s;
  }
  return s;
}

const char* stateName(State s) {
  switch (s) {
    case State::Boot: return "boot";
    case State::WifiSetup: return "wifi-setup";
    case State::WifiConnecting: return "wifi-connecting";
    case State::Unpaired: return "unpaired";
    case State::Pairing: return "pairing";
    case State::Paired: return "paired";
    case State::Printing: return "printing";
  }
  return "?";
}

// ---- /token poll ------------------------------------------------------------------

PairPoll pairPollOutcome(HttpOutcome o, bool parsed, TokenStatus status) {
  switch (o) {
    case HttpOutcome::Unauthorized: return PairPoll::Restart;
    case HttpOutcome::Ok:
      if (!parsed) return PairPoll::Retry;
      return status == TokenStatus::Approved ? PairPoll::Approved : PairPoll::Wait;
    default: return PairPoll::Retry;
  }
}

// ---- PairSlipPolicy -----------------------------------------------------------

bool PairSlipPolicy::onNewCode(uint32_t nowMs, uint32_t expiresInSec) {
  codeStartMs_ = nowMs;
  codeTtlMs_ = expiresInSec * 1000u;
  havePrinted_ = false;
  if (printPending_) return true;
  return autoPrints_ < maxAuto_;
}

PairSlipPolicy::ButtonAction PairSlipPolicy::onButton(uint32_t nowMs) {
  uint32_t age = nowMs - codeStartMs_;
  bool fresh = codeTtlMs_ > 0 && age < codeTtlMs_ && codeTtlMs_ - age >= kMinCodeLifeForPrintMs;
  if (fresh) return ButtonAction::PrintCurrent;
  printPending_ = true;
  return ButtonAction::PairThenPrint;
}

void PairSlipPolicy::markPrinted(bool byButton) {
  if (!byButton && !printPending_ && autoPrints_ < maxAuto_) autoPrints_++;
  printPending_ = false;
  havePrinted_ = true;
}

void PairSlipPolicy::reset() {
  autoPrints_ = 0;
  havePrinted_ = false;
  printPending_ = false;
  codeStartMs_ = 0;
  codeTtlMs_ = 0;
}

bool PairSlipPolicy::printedCodeLive(uint32_t nowMs) const {
  return havePrinted_ && (nowMs - codeStartMs_) < codeTtlMs_;
}

// ---- Button -------------------------------------------------------------------

Button::Ev Button::update(bool pressed, uint32_t nowMs) {
  if (pressed != raw_) {
    raw_ = pressed;
    rawSince_ = nowMs;
  }
  Ev ev = Ev::None;
  if (raw_ != stable_ && nowMs - rawSince_ >= debounce_) {
    stable_ = raw_;
    if (stable_) {
      pressStart_ = rawSince_;
      longFired_ = false;
    } else if (!longFired_) {
      ev = Ev::Short;
    }
  }
  if (stable_ && !longFired_ && nowMs - pressStart_ >= long_) {
    longFired_ = true;
    ev = Ev::Long;
  }
  return ev;
}

// ---- LED ------------------------------------------------------------------------

namespace {
constexpr Rgb kOff{0, 0, 0};
constexpr Rgb kCyan{0, 24, 24};
constexpr Rgb kPurple{24, 0, 32};
constexpr Rgb kYellow{32, 24, 0};
constexpr Rgb kBlue{0, 0, 40};
constexpr Rgb kOrange{40, 12, 0};
constexpr Rgb kGreen{0, 24, 0};
constexpr Rgb kWhite{32, 32, 32};
constexpr Rgb kRed{48, 0, 0};

bool blink(uint32_t now, uint32_t periodMs, uint32_t onMs) { return (now % periodMs) < onMs; }
}  // namespace

Rgb ledColor(const LedInputs& in) {
  if (in.buttonHeldMs >= 5000) return blink(in.nowMs, 200, 100) ? kRed : kOff;  // reset armed
  if (in.buttonHeldMs >= 1500) return kRed;                                      // keep holding...
  if (in.buttonHeldMs > 0) return kWhite;                                        // press acknowledged
  if (in.errorFlash) return blink(in.nowMs, 300, 150) ? kRed : kOff;
  switch (in.state) {
    case State::Boot: return kCyan;
    case State::WifiSetup: return blink(in.nowMs, 1000, 500) ? kPurple : kOff;
    case State::WifiConnecting: return blink(in.nowMs, 500, 250) ? kYellow : kOff;
    case State::Unpaired:
    case State::Pairing:
      if (in.backingOff) return blink(in.nowMs, 500, 250) ? kYellow : kOff;
      if (in.printedCodeLive) return blink(in.nowMs, 2000, 1000) ? kBlue : kOff;
      return blink(in.nowMs, 1000, 500) ? kOrange : kOff;  // press the button for a code
    case State::Paired:
      if (in.backingOff) return blink(in.nowMs, 500, 250) ? kYellow : kOff;
      return kGreen;
    case State::Printing: return kWhite;
  }
  return kOff;
}

}  // namespace tcgp
