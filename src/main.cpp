// TCGLense ATOM Printer firmware - the Arduino glue.
//
// The protocol, state machine, retry policy, raster composition and ESC/POS
// maths live in lib/tcgp_core (pure C++, host-tested). This file wires them
// to Wi-Fi, HTTP, the UART, NVS, the button and the LED.
#include <Arduino.h>
#include <WiFi.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

#include <atomic>

#include "api_client.h"
#include "backoff.h"
#include "config.h"
#include "device_state.h"
#include "printer_uart.h"
#include "protocol.h"
#include "raster.h"
#include "storage.h"
#include "url.h"
#include "wifi_setup.h"

using namespace tcgp;

namespace {

// ---------------------------------------------------------------- globals

PrinterUart g_printer;
Storage g_storage;
Settings g_settings;
WifiSetup g_wifi;
ApiClient g_api;
PairSlipPolicy g_pairPolicy(PAIR_AUTO_PRINTS);
Backoff g_backoff(NET_BACKOFF_BASE_MS, NET_BACKOFF_CAP_MS);

State g_state = State::Boot;
uint8_t* g_raster = nullptr;  // kMaxRasterBytes, allocated once at boot
std::string g_apSsid;

PairInfo g_pair;              // the live pairing (Pairing state)
uint32_t g_pairStartedMs = 0;
uint32_t g_nextActionMs = 0;  // backoff / poll interval gate
bool g_wifiSlipPrinted = false;

uint32_t g_jobsPrinted = 0, g_jobsFailed = 0;
std::string g_lastJob;

// Shared with the UI task.
std::atomic<uint8_t> g_ledState{(uint8_t)State::Boot};
std::atomic<bool> g_ledCodeLive{false};
std::atomic<bool> g_ledBackoff{false};
std::atomic<uint32_t> g_errorUntil{0};
std::atomic<bool> g_shortPress{false};
std::atomic<bool> g_factoryReset{false};

// ---------------------------------------------------------------- helpers

bool timeReached(uint32_t t) { return (int32_t)(millis() - t) >= 0; }

void feedWatchdog() { esp_task_wdt_reset(); }

void setState(State s) {
  if (s != g_state) log_i("state %s -> %s", stateName(g_state), stateName(s));
  g_state = s;
  g_ledState = (uint8_t)s;
}

void flashError(uint32_t ms = 3000) { g_errorUntil = millis() + ms; }

void backOff(const char* what, const ApiResponse& r) {
  uint32_t d = g_backoff.nextDelayMs(esp_random());
  log_w("%s failed (status %d %s); retry in %u ms", what, r.status, r.error.c_str(), (unsigned)d);
  g_ledBackoff = true;
  g_nextActionMs = millis() + d;
  if (r.status <= 0) g_api.disconnect();
}

void netOk() {
  g_backoff.reset();
  g_ledBackoff = false;
}

void rateLimited(const char* what, const ApiResponse& r) {
  uint32_t s = r.retryAfter ? r.retryAfter : 5;
  log_w("%s rate limited; waiting %u s", what, (unsigned)s);
  g_nextActionMs = millis() + s * 1000UL;
}

std::string randomPassword() {
  const char* alphabet = "abcdefghjkmnpqrstuvwxyz23456789";  // no l/1/o/0/i
  std::string pw;
  for (int i = 0; i < 10; i++) pw.push_back(alphabet[esp_random() % 31]);
  return pw;
}

std::string deviceSuffix() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char buf[5];
  snprintf(buf, sizeof(buf), "%02X%02X", mac[4], mac[5]);
  return buf;
}

void printCanvas(const Canvas& c) {
  // Printing at 9600 baud takes tens of seconds; drop any idle kept-alive TLS
  // socket first so the next request doesn't stall on a peer-closed connection.
  g_api.disconnect();
  g_printer.printCanvas(c, feedWatchdog);
}

void applyServer() {
  BaseUrl b = normalizeBaseUrl(g_settings.server);
  if (!b.ok) b = normalizeBaseUrl(TCGP_DEFAULT_SERVER);
  g_settings.server = b.url;
  g_api.configure(b.url, b.https);
  if (!b.https) log_w("server %s is plain http:// - only for a trusted LAN / development", b.url.c_str());
}

bool haveCredential() {
  return isValidPrinterToken(g_settings.token) && g_settings.tokenServer == g_settings.server;
}

void wipeCredential() {
  g_storage.clearCredential();
  g_settings.token.clear();
  g_settings.tokenServer.clear();
  g_settings.printerId = 0;
  g_settings.printerName.clear();
  g_api.setToken("");
  g_pairPolicy.reset();
}

// ---------------------------------------------------------------- UI task

void uiTask(void*) {
  Button button(30, 5000);
  pinMode(PIN_BUTTON, INPUT);  // GPIO39 is input-only; the ATOM has an external pull-up
  bool resetDone = false;
  // A button held at power-on asked for UART recovery (setup()); ignore that
  // hold until it is released so it can never turn into a factory reset.
  while (digitalRead(PIN_BUTTON) == LOW) {
    neopixelWrite(PIN_LED, 24, 0, 24);
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  for (;;) {
    uint32_t now = millis();
    Button::Ev ev = button.update(digitalRead(PIN_BUTTON) == LOW, now);
    if (ev == Button::Ev::Short) g_shortPress = true;
    if (ev == Button::Ev::Long && !resetDone) {
      resetDone = true;
      g_factoryReset = true;
    }
    LedInputs in;
    in.state = (State)g_ledState.load();
    in.printedCodeLive = g_ledCodeLive;
    in.backingOff = g_ledBackoff;
    in.errorFlash = !timeReached(g_errorUntil);
    in.buttonHeldMs = button.heldMs(now);
    in.nowMs = now;
    if (g_factoryReset) in.buttonHeldMs = 5000;  // keep flashing red until we reboot
    Rgb c = ledColor(in);
    neopixelWrite(PIN_LED, c.r, c.g, c.b);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void factoryReset() {
  log_w("factory reset");
  g_storage.wipe();
  g_wifi.eraseWifi();
#if defined(PRINTER_FAST_BAUD) && PRINTER_FAST_BAUD
  g_printer.recoverDefaultBaud();  // leave the module at its documented default
#endif
  delay(1500);  // let the red flashing be seen
  ESP.restart();
}

// ---------------------------------------------------------------- slips

void printWifiSlip() {
  printCanvas(wifiSetupSlip(g_apSsid, g_settings.apPassword, WiFi.softAPIP().toString().c_str(),
                            g_settings.server));
}

void printPairSlip() {
  uint32_t elapsed = (millis() - g_pairStartedMs) / 1000;
  uint32_t left = g_pair.expiresInSec > elapsed ? g_pair.expiresInSec - elapsed : 0;
  printCanvas(pairingSlip(g_pair.userCode, g_pair.verificationUrl, g_settings.server, left));
  log_i("pairing code %s printed", g_pair.userCode.c_str());
}

void printStatusSlip() {
  StatusInfo s;
  s.firmware = TCGP_FIRMWARE_VERSION;
  s.printerName = g_settings.printerName;
  s.printerId = g_settings.printerId;
  s.server = g_settings.server;
  s.ssid = g_wifi.ssid();
  s.rssi = WiFi.RSSI();
  s.ip = WiFi.localIP().toString().c_str();
  s.uptimeSec = millis() / 1000;
  s.freeHeap = ESP.getFreeHeap();
  s.largestBlock = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  s.jobsPrinted = g_jobsPrinted;
  s.jobsFailed = g_jobsFailed;
  s.lastJob = g_lastJob;
  s.baud = g_printer.baud();
  printCanvas(statusSlip(s));
}

// ---------------------------------------------------------------- pairing

void startPairing() {
  ApiResponse r = g_api.postJson(pairPath(), pairRequestBody(kModel, TCGP_FIRMWARE_VERSION), false);
  HttpOutcome o = classifyStatus(r.status);
  if (o == HttpOutcome::RateLimited) return rateLimited("pair", r);
  if (o != HttpOutcome::Ok) return backOff("pair", r);
  std::string err;
  PairInfo p;
  if (!parsePairResponse(r.body.data(), r.body.size(), p, err)) {
    r.error = err;
    return backOff("pair (bad response)", r);
  }
  netOk();
  g_pair = p;
  g_pairStartedMs = millis();
  g_nextActionMs = millis() + p.intervalSec * 1000UL;
  setState(transition(g_state, Event::PairStarted, false));
  log_i("pairing started: code %s, expires in %u s", p.userCode.c_str(), (unsigned)p.expiresInSec);
  bool byButton = g_pairPolicy.printPending();
  if (g_pairPolicy.onNewCode(millis(), p.expiresInSec)) {
    printPairSlip();
    g_pairPolicy.markPrinted(byButton);
  }
}

void pollToken() {
  // No local expiry check here: the server re-arms a pairing's expiry when the
  // user approves it, so only its 401 ends a pairing (see pairPollOutcome).
  // A late approval or a poll delayed by Wi-Fi/backoff still pairs.
  ApiResponse r = g_api.postJson(tokenPath(), tokenRequestBody(g_pair.deviceSecret), false);
  HttpOutcome o = classifyStatus(r.status);
  TokenInfo t;
  std::string err;
  bool parsed = o == HttpOutcome::Ok && parseTokenResponse(r.body.data(), r.body.size(), t, err);
  switch (pairPollOutcome(o, parsed, t.status)) {
    case PairPoll::Restart:
      netOk();
      log_i("pairing ended by the server (401); starting a new one");
      setState(transition(g_state, Event::PairExpired, false));
      return;
    case PairPoll::Retry:
      if (o == HttpOutcome::RateLimited) return rateLimited("token", r);
      if (o == HttpOutcome::Ok) {
        r.error = err;
        return backOff("token (bad response)", r);
      }
      return backOff("token", r);
    case PairPoll::Wait:
      netOk();
      g_nextActionMs = millis() + g_pair.intervalSec * 1000UL;
      return;
    case PairPoll::Approved:
      netOk();
      break;
  }
  g_storage.saveCredential(t.token, g_settings.server, t.printerId, t.name);
  g_settings.token = t.token;
  g_settings.tokenServer = g_settings.server;
  g_settings.printerId = t.printerId;
  g_settings.printerName = t.name;
  g_api.setToken(t.token);
  g_pair = PairInfo();
  setState(transition(g_state, Event::Approved, true));
  log_i("paired as printer %lld (%s)", t.printerId, t.name.c_str());
  printCanvas(messageSlip("Paired!", "This printer is now \"" + t.name +
                                         "\". Use the print button on a card in TCGLense to send it a job."));
}

// ---------------------------------------------------------------- jobs

void onUnauthorized() {
  log_w("printer credential rejected (401): wiping it and pairing again");
  wipeCredential();
  setState(transition(g_state, Event::Unauthorized, false));
}

// Returns false if the job ended in a 401 (credential wiped).
bool sendAck(uint32_t jobId, bool printed, const std::string& detail) {
  std::string body = ackRequestBody(printed, detail);
  Backoff ackBackoff(1000, 30000);
  for (int attempt = 0; attempt < 6; attempt++) {
    feedWatchdog();
    ApiResponse r = g_api.postJson(ackPath(jobId), body, true);
    HttpOutcome o = classifyStatus(r.status);
    if (o == HttpOutcome::Ok || o == HttpOutcome::NotFound) return true;  // 404: job gone, nothing to do
    if (o == HttpOutcome::Unauthorized) return false;
    uint32_t d = o == HttpOutcome::RateLimited ? r.retryAfter * 1000UL : ackBackoff.nextDelayMs(esp_random());
    if (r.status <= 0) g_api.disconnect();
    log_w("ack %u failed (status %d); retry in %u ms", (unsigned)jobId, r.status, (unsigned)d);
    uint32_t until = millis() + d;
    while (!timeReached(until)) {
      feedWatchdog();
      delay(50);
    }
  }
  log_e("giving up acking job %u", (unsigned)jobId);
  return true;
}

enum class Download { Ok, Failed, Gone, Unauthorized };

Download downloadRaster(const JobInfo& job, std::string& err) {
  const uint32_t chunks = chunkCount(job.size);
  for (uint32_t i = 0; i < chunks; i++) {
    Chunk c = chunkAt(job.size, i);
    Backoff chunkBackoff(500, 8000);
    for (int attempt = 0;; attempt++) {
      feedWatchdog();
      ApiResponse r = g_api.getBytes(rasterPath(job.id, c.offset, c.length), g_raster + c.offset, c.length,
                                     feedWatchdog);
      HttpOutcome o = classifyStatus(r.status);
      if (o == HttpOutcome::Ok) break;
      if (o == HttpOutcome::Unauthorized) return Download::Unauthorized;
      if (o == HttpOutcome::NotFound) return Download::Gone;
      bool retryable = o == HttpOutcome::Transient || o == HttpOutcome::RateLimited || r.status < 0;
      if (!retryable || attempt >= 3) {
        err = "download failed at byte " + std::to_string(c.offset) + ": " +
              (r.status > 0 ? "HTTP " + std::to_string(r.status) : r.error);
        return Download::Failed;
      }
      uint32_t d = o == HttpOutcome::RateLimited ? r.retryAfter * 1000UL : chunkBackoff.nextDelayMs(esp_random());
      if (r.status <= 0) g_api.disconnect();
      uint32_t until = millis() + d;
      while (!timeReached(until)) {
        feedWatchdog();
        delay(20);
      }
    }
  }
  return Download::Ok;
}

void handleJob(const JobInfo& job) {
  setState(transition(g_state, Event::JobClaimed, true));
  std::string err;
  bool ok = validateJob(job, err);
  if (ok && g_raster == nullptr) {
    ok = false;
    err = "printer out of memory";
  }
  if (ok) {
    Download d = downloadRaster(job, err);
    if (d == Download::Unauthorized) return onUnauthorized();
    if (d == Download::Gone) {
      log_w("job %u disappeared while downloading (canceled/unpaired)", (unsigned)job.id);
      g_lastJob = "#" + std::to_string(job.id) + " gone";
      setState(transition(g_state, Event::JobDone, true));
      return;
    }
    ok = d == Download::Ok;
  }
  if (!ok) {
    // Nothing is printed: a job is all or nothing.
    log_w("job %u failed: %s", (unsigned)job.id, err.c_str());
    flashError();
    g_jobsFailed++;
    g_lastJob = "#" + std::to_string(job.id) + " failed";
    if (!sendAck(job.id, false, err)) return onUnauthorized();
    setState(transition(g_state, Event::JobDone, true));
    return;
  }
  log_i("printing job %u: %u rows x %u copies", (unsigned)job.id, (unsigned)job.height, (unsigned)job.copies);
  // Printing at 9600 baud takes 35-90 s; drop the kept-alive TLS socket now so
  // sendAck() opens a fresh connection instead of stalling on a stale one.
  g_api.disconnect();
  g_printer.printRaster(g_raster, job.height, job.copies, feedWatchdog);
  g_jobsPrinted++;
  g_lastJob = "#" + std::to_string(job.id) + " printed";
  if (!sendAck(job.id, true, "")) return onUnauthorized();
  setState(transition(g_state, Event::JobDone, true));
}

void pollJobs() {
  ApiResponse r = g_api.getJson(nextJobPath(kJobWaitSeconds), true);
  HttpOutcome o = classifyStatus(r.status);
  if (o == HttpOutcome::Unauthorized) return onUnauthorized();
  if (o == HttpOutcome::RateLimited) return rateLimited("jobs/next", r);
  if (o != HttpOutcome::Ok) return backOff("jobs/next", r);
  NextJob kind;
  JobInfo job;
  std::string err;
  if (!parseNextJobResponse(r.body.data(), r.body.size(), kind, job, err)) {
    r.error = err;
    return backOff("jobs/next (bad response)", r);
  }
  netOk();
  if (kind == NextJob::Job) handleJob(job);
}

// ---------------------------------------------------------------- button

void onShortPress() {
  switch (g_state) {
    case State::WifiSetup:
    case State::WifiConnecting:
      if (g_wifi.portalActive()) printWifiSlip();
      else g_wifi.openPortal();  // Wi-Fi trouble: open the portal now, slip prints when it opens
      break;
    case State::Unpaired:
      g_pairPolicy.onButton(millis());  // no code yet: print the next one
      g_nextActionMs = millis();
      break;
    case State::Pairing:
      if (g_pairPolicy.onButton(millis()) == PairSlipPolicy::ButtonAction::PrintCurrent) {
        printPairSlip();
        g_pairPolicy.markPrinted(true);
      } else {
        setState(transition(g_state, Event::NewCodeRequested, false));  // fresh code, then print
        g_nextActionMs = millis();
      }
      break;
    case State::Paired:
      printStatusSlip();
      break;
    default:
      break;
  }
}

}  // namespace

// ---------------------------------------------------------------- setup / loop

void setup() {
  Serial.begin(115200);
  log_i("TCGLense printer firmware %s", TCGP_FIRMWARE_VERSION);

  // Grab the job buffer first, while the heap is unfragmented.
  g_raster = (uint8_t*)heap_caps_malloc(kMaxRasterBytes, MALLOC_CAP_8BIT);
  log_i("raster buffer %s; heap free %u, largest block %u", g_raster ? "ok" : "FAILED",
        (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

  esp_task_wdt_init(WATCHDOG_TIMEOUT_S, true);
  esp_task_wdt_add(nullptr);

  pinMode(PIN_BUTTON, INPUT);
  bool buttonAtBoot = digitalRead(PIN_BUTTON) == LOW;
  xTaskCreatePinnedToCore(uiTask, "ui", 3072, nullptr, 2, nullptr, 1);

  g_printer.begin();
  if (buttonAtBoot) g_printer.recoverDefaultBaud();  // see README "UART recovery"

  g_storage.load(g_settings);
  if (g_settings.server.empty()) g_settings.server = TCGP_DEFAULT_SERVER;
  applyServer();
  if (haveCredential()) g_api.setToken(g_settings.token);
  if (g_settings.apPassword.size() < 8) {
    g_settings.apPassword = randomPassword();
    g_storage.saveApPassword(g_settings.apPassword);
  }
  g_apSsid = "TCGLense-Printer-" + deviceSuffix();
  log_i("setup hotspot %s / %s; server %s; %s", g_apSsid.c_str(), g_settings.apPassword.c_str(),
        g_settings.server.c_str(), haveCredential() ? "paired" : "unpaired");

  g_wifi.begin(g_apSsid, g_settings.apPassword, g_settings.server);
  setState(g_wifi.portalActive() ? State::WifiSetup : State::WifiConnecting);
}

void loop() {
  feedWatchdog();
  if (g_factoryReset) factoryReset();

  // Server URL submitted in the portal.
  std::string submitted;
  if (g_wifi.takeSubmittedServer(submitted)) {
    BaseUrl b = normalizeBaseUrl(submitted);
    if (b.ok) {
      g_settings.server = b.url;
      g_storage.saveServer(b.url);
      applyServer();
      g_api.setToken(haveCredential() ? g_settings.token : "");
      log_i("server set to %s", b.url.c_str());
    } else {
      log_w("server URL rejected: %s", b.error.c_str());
      printCanvas(messageSlip("Server URL not saved", "\"" + submitted + "\": " + b.error +
                                                          ". Still using " + g_settings.server + "."));
    }
  }

  bool up = g_wifi.process();
  if (g_wifi.takePortalOpened()) {
    setState(transition(g_state, Event::PortalOpened, false));
    // Print the setup slip by itself only the first time on a device with
    // no saved network; otherwise the button prints it.
    if (!g_wifi.hasSavedWifi() && !g_wifiSlipPrinted) {
      g_wifiSlipPrinted = true;
      printWifiSlip();
    }
  }
  if (!up) {
    if (g_state != State::WifiSetup && g_state != State::WifiConnecting && g_state != State::Boot)
      setState(transition(g_state, Event::WifiDown, haveCredential()));
    if (g_wifi.portalActive() && g_state != State::WifiSetup) setState(State::WifiSetup);
    if (!g_wifi.portalActive() && g_state == State::WifiSetup) setState(State::WifiConnecting);
  } else if (g_state == State::WifiSetup || g_state == State::WifiConnecting || g_state == State::Boot) {
    log_i("Wi-Fi up: %s, IP %s", g_wifi.ssid().c_str(), WiFi.localIP().toString().c_str());
    setState(transition(g_state, Event::WifiUp, haveCredential()));
    // A pairing that was live when Wi-Fi dropped is still worth polling.
    if (g_state == State::Unpaired && !g_pair.deviceSecret.empty()) setState(State::Pairing);
  }

  if (g_shortPress.exchange(false)) onShortPress();
  g_ledCodeLive = g_pairPolicy.printedCodeLive(millis());

  if (!up || !timeReached(g_nextActionMs)) {
    delay(20);
    return;
  }
  switch (g_state) {
    case State::Unpaired:
      g_pair = PairInfo();
      startPairing();
      break;
    case State::Pairing:
      pollToken();
      break;
    case State::Paired:
      pollJobs();  // blocks up to the 25 s long-poll
      break;
    default:
      delay(20);
      break;
  }
}
