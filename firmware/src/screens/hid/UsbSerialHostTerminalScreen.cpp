#include "screens/hid/UsbSerialHostTerminalScreen.h"

#ifdef DEVICE_HAS_USB_HOST

#include "ui/actions/InputNumberAction.h"
#include "ui/actions/InputSelectAction.h"
#include "ui/actions/ShowStatusAction.h"
#include "utils/terminal/UsbHostTransport.h"

const char* UsbSerialHostTerminalScreen::_startFailedMessage() const {
  switch (UsbHostUtil::instance().openError()) {
    case UsbHostUtil::OPEN_NO_DEVICE: return "Device unplugged";
    case UsbHostUtil::OPEN_NO_MEMORY: return "Not enough memory";
    case UsbHostUtil::OPEN_SETUP:     return "Device rejected setup";
    default:                          return "Can't open device";
  }
}

uint8_t UsbSerialHostTerminalScreen::_transportItems(ListItem* out, uint8_t max) {
  if (max < 5) return 0;
  snprintf(_baudLabel, sizeof(_baudLabel), "%lu", (unsigned long)_config.baud);
  snprintf(_formatLabel, sizeof(_formatLabel), "%c%c%c", '0' + _config.dataBits, _config.parity, '0' + _config.stopBits);
  out[0] = {"Preset",      _presetLabel};
  out[1] = {"Baud Rate",   _baudLabel};
  out[2] = {"Format",      _formatLabel};
  out[3] = {"DTR/RTS",     _config.dtrRts ? "On" : "Off"};
  out[4] = {"Received CR", _receivedCrEndsLine ? "New line" : "Rewrite line"};
  return 5;
}

void UsbSerialHostTerminalScreen::_onTransportItem(uint8_t index) {
  switch (index) {
    case 0: _applyPreset();                    break;
    case 1: _configBaud();                     break;
    case 2: _configFormat();                   break;
    case 3: _config.dtrRts = !_config.dtrRts;  _presetLabel = "-"; break;
    case 4: _receivedCrEndsLine = !_receivedCrEndsLine; _presetLabel = "-"; break;
    default:                                   break;
  }
  _refreshItems();
}

void UsbSerialHostTerminalScreen::_applyPreset() {
  static constexpr InputSelectAction::Option presets[] = {
    {"ELM327 / OBD",    "obd"},
    {"ESP32 / Arduino", "esp"},
    {"ESP32 CLI",       "cli"},
    {"Pi Pico",         "pico"},
    {"Router console",  "router"},
  };
  const char* v = InputSelectAction::popup("Preset", presets, 5, nullptr);
  if (!v) return;

  // Every preset is 8N1; they differ in rate, how a received CR is shown, what
  // Enter sends, and whether DTR/RTS is asserted. ESP32 CLI fits text-command
  // firmwares on a native-USB board (Marauder, Bit Pirate, Deauther): there the
  // baud is nominal, LF is what matters, and DTR must be asserted or the CDC
  // device keeps its serial closed and sends nothing.
  _config.dataBits = 8;
  _config.parity   = 'N';
  _config.stopBits = 1;
  _config.dtrRts   = false;  // default off: never auto-reset a board the user just wired up
  _receivedCrEndsLine = false;
  if      (!strcmp(v, "obd"))    { _config.baud = 38400;  _receivedCrEndsLine = true; _setLineEnding(LINE_END_CR); _presetLabel = "ELM327 / OBD"; }
  else if (!strcmp(v, "esp"))    { _config.baud = 115200; _setLineEnding(LINE_END_LF); _presetLabel = "ESP32 / Arduino"; }
  else if (!strcmp(v, "cli"))    { _config.baud = 115200; _config.dtrRts = true; _setLineEnding(LINE_END_LF); _presetLabel = "ESP32 CLI"; }
  else if (!strcmp(v, "pico"))   { _config.baud = 115200; _setLineEnding(LINE_END_CR); _presetLabel = "Pi Pico"; }
  else if (!strcmp(v, "router")) { _config.baud = 9600;   _setLineEnding(LINE_END_CR); _presetLabel = "Router console"; }
}

void UsbSerialHostTerminalScreen::_configBaud() {
  char current[12];
  snprintf(current, sizeof(current), "%lu", (unsigned long)_config.baud);

  InputSelectAction::Option bauds[] = {
    {"Auto-detect", "auto"},
    {"Custom", "custom"},
    {"9600",   "9600"},   {"19200",  "19200"},  {"38400",  "38400"},  {"57600",  "57600"},
    {"115200", "115200"}, {"230400", "230400"}, {"460800", "460800"}, {"921600", "921600"},
  };
  constexpr uint8_t count = sizeof(bauds) / sizeof(bauds[0]);

  // A rate that isn't listed is the custom one: show it there, selected.
  bool listed = false;
  for (uint8_t i = 2; i < count; ++i) listed |= strcmp(bauds[i].value, current) == 0;
  if (!listed) bauds[1].sublabel = current;

  const char* value = InputSelectAction::popup("Baud Rate", bauds, count, listed ? current : "custom");
  if (!value) return;
  if (!strcmp(value, "auto")) {
    _autoBaud();  // shows its own progress and result
    return;
  }
  if (strcmp(value, "custom") != 0) {
    _config.baud = strtoul(value, nullptr, 10);
    _presetLabel = "-";
    return;
  }
  const int custom = InputNumberAction::popup("Custom Baud Rate", 300, 2000000, _config.baud);
  if (!InputNumberAction::wasCancelled()) { _config.baud = custom; _presetLabel = "-"; }
}

void UsbSerialHostTerminalScreen::_configFormat() {
  static constexpr InputSelectAction::Option formats[] = {
    {"8N1", "8N1"}, {"8E1", "8E1"}, {"8O1", "8O1"},
    {"8N2", "8N2"}, {"7E1", "7E1"}, {"7O1", "7O1"},
  };
  const char* value = InputSelectAction::popup("Format", formats, 6, _formatLabel);
  if (!value) return;
  _config.dataBits = value[0] - '0';
  _config.parity   = value[1];
  _config.stopBits = value[2] - '0';
  _presetLabel     = "-";
}

// Opens the adapter at each common rate and keeps the one whose bytes look like
// serial text. First listens passively (a board already printing is detected
// without touching it); only if nothing is heard does it send a single CR to
// nudge line-based devices such as an ELM327. The host stack is already running
// underneath, so this just reconfigures the port, it does not re-enumerate.
bool UsbSerialHostTerminalScreen::_autoBaud() {
  static constexpr uint32_t RATES[] = {115200, 9600, 38400, 57600, 19200, 230400, 4800, 460800};
  auto& host = UsbHostUtil::instance();

  // Repaint the setup list first, like the network terminals: it clears the
  // baud popup so the status box sits over the framed list, not over popup
  // remnants. _refreshItems() repaints again once detection returns.
  render();
  ShowStatusAction::show("Detecting baud rate...", 0);

  uint32_t bestBaud  = 0;
  int      bestScore = 0;  // printable bytes seen at the best rate so far
  uint8_t  buf[128];

  for (uint32_t rate : RATES) {
    UsbHostUtil::SerialConfig cfg = _config;
    cfg.baud   = rate;
    cfg.dtrRts = false;  // probing must not assert DTR and reset an attached board
    if (!host.openSerial(cfg)) continue;

    // Drop whatever was framed at the previous (wrong) rate while it settles.
    // delay() yields so the USB task can run and the watchdog stays fed.
    for (uint32_t t = millis(); millis() - t < 60;) { host.readSerial(buf, sizeof(buf)); delay(2); }

    int printable = 0, total = 0;
    for (int pass = 0; pass < 2 && total < 4; ++pass) {
      if (pass == 1) host.writeSerial((const uint8_t*)"\r", 1);  // nudge silent devices
      const uint32_t window = pass == 0 ? 200 : 300;
      for (uint32_t t = millis(); millis() - t < window && total < 96;) {
        const size_t n = host.readSerial(buf, sizeof(buf));
        for (size_t i = 0; i < n; ++i) {
          ++total;
          const uint8_t c = buf[i];
          if ((c >= 0x20 && c <= 0x7E) || c == '\r' || c == '\n' || c == '\t') ++printable;
        }
        delay(2);  // yield between reads; the stream buffer holds data meanwhile
      }
    }
    host.closeSerial();

    // Need a few bytes, mostly printable; keep the rate with the most clean text.
    if (total >= 3 && printable * 4 >= total * 3 && printable > bestScore) {
      bestScore = printable;
      bestBaud  = rate;
    }
  }

  render();  // clear the "Detecting..." box before the (narrower) result box
  if (bestBaud == 0) {
    ShowStatusAction::show("Baud rate not detected", -1);  // wait for a key
    return false;  // _refreshItems() repaints the frame after this returns
  }
  _config.baud = bestBaud;
  _presetLabel = "-";
  char msg[32];
  snprintf(msg, sizeof(msg), "Detected %lu baud", (unsigned long)bestBaud);
  ShowStatusAction::show(msg, 1200);
  return true;  // _refreshItems() repaints the frame after this returns
}

TerminalTransport* UsbSerialHostTerminalScreen::_createTransport() {
  return new UsbHostTransport(_config);
}

#endif  // DEVICE_HAS_USB_HOST
