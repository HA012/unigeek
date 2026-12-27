#include "utils/terminal/UsbHostTransport.h"

#include "core/Device.h"

#ifdef DEVICE_HAS_USB_HOST

bool UsbHostTransport::_open() {
  auto& host = UsbHostUtil::instance();
  UsbHostUtil::DeviceInfo info;
  if (!host.device(info)) return false;
  _chip = info.chip;
  return host.openSerial(_config);
}

void UsbHostTransport::status(char* out, size_t len) const {
  // Boards that supply 5V show it live, so a brown-out (a device drawing more
  // than the port gives) is visible before the terminal just goes quiet.
  const uint32_t now = millis();
  if (_powerSuffix[0] == '\0' || now - _powerPollMs >= 1000) {
    _powerPollMs    = now;
    _powerSuffix[0] = '\0';
    if (Uni.Power.hasUsbOutput()) {
      const uint16_t mv = Uni.Power.getUsbMillivolts();
      if (mv > 0) snprintf(_powerSuffix, sizeof(_powerSuffix), "  %u.%uV", mv / 1000, (mv % 1000) / 100);
    }
  }
  snprintf(out, len, "%s  %lu %u%c%u%s", usb::chipName(_chip), (unsigned long)_config.baud,
           _config.dataBits, _config.parity, _config.stopBits, _powerSuffix);
}

#endif  // DEVICE_HAS_USB_HOST
