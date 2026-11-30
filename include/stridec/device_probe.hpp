#ifndef STRIDEC_DEVICE_PROBE_HPP
#define STRIDEC_DEVICE_PROBE_HPP

#include "stridec/board_builder.hpp"

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace strd {

struct UsbDeviceInfo {
  std::string vidPid;      // Uppercase "VID:PID", e.g. "0483:374B"
  std::string port;        // Associated serial port if any, e.g. "COM6"
  std::string description; // Optional OS device description
};

struct BoardCatalogEntry {
  std::string boardName;
  std::string deviceName;
  std::vector<std::string> platforms;
  std::vector<std::string> usbIds; // Uppercase "VID:PID"
  std::string meta;
};

struct ProbedDevice {
  std::string kind;        // "serial", "usb", or "probe"
  std::string port;        // e.g. "COM6" (empty for non-serial USB / SWD probe)
  std::string vidPid;      // Uppercase "VID:PID"
  std::string description; // Optional OS device description
  std::vector<std::string> boards;    // Candidate or confirmed board names
  std::string device;                 // Identified MCU/device if probed
  std::vector<std::string> platforms; // Supporting platforms for matched boards
  std::string probeMethod;            // "usb", "picotool", "openocd", "probe-rs"
  bool confirmed = false;             // True if uniquely identified
};

struct ProbeOptions {
  std::string strideRoot;
  bool activeProbe = true;
  bool verbose = false;
};

// Enumerates currently connected USB devices (including non-serial devices).
std::vector<UsbDeviceInfo> enumeratePresentUsbDevices();

// Loads all board definitions from <strideRoot>/hardware/*/boards/*.stride.
std::vector<BoardCatalogEntry> loadBoardCatalog(const std::string &strideRoot);

// Matches enumerated serial ports and USB devices against the board catalog.
std::vector<ProbedDevice>
matchConnectedDevices(const std::vector<SerialDeviceInfo> &serials,
                      const std::vector<UsbDeviceInfo> &usbDevices,
                      const std::vector<BoardCatalogEntry> &catalog);

// Narrows candidate boards (or adds a probed entry) using a probed device name.
void applyProbedDeviceMatch(std::vector<ProbedDevice> &devices,
                            const std::string &deviceName,
                            const std::string &probeMethod,
                            const std::vector<BoardCatalogEntry> &catalog,
                            const std::string &vidPidHint = "");

// Maps an STM32 DBGMCU_IDCODE (bits [11:0] DEV_ID) to a Stride device name.
std::string identifyStm32FromIdcode(uint32_t idcode);

// Parses OpenOCD `mdw` output for CPUID (0xE000ED00) and DBGMCU_IDCODE
// (0x40015800 / 0xE0042000) into a Stride device name.
std::string identifyStm32FromOpenOcdOutput(const std::string &output);

// Parses `picotool info` output into a Stride device name ("RP2040" / "RP2350").
std::string identifyPicoFromPicotoolOutput(const std::string &output);

// Full discovery: enumerates serial + USB devices, matches against the board
// catalog, and optionally runs non-destructive tool probes.
std::vector<ProbedDevice>
probeConnectedDevices(const ProbeOptions &opts,
                      std::ostream *verboseOut = nullptr);

} // namespace strd

#endif // STRIDEC_DEVICE_PROBE_HPP
