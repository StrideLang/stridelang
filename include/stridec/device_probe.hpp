#ifndef STRIDEC_DEVICE_PROBE_HPP
#define STRIDEC_DEVICE_PROBE_HPP

#include "stridec/board_builder.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace strd {

class ResolvedHardware;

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

// Runs `picotool info` and returns the identified Pico device ("RP2040" /
// "RP2350"), or empty string if no Pico is detected or picotool fails.
// When `responded` is non-null, sets it to true iff `picotool info` exited 0.
std::string probePicoDeviceWithPicotool(const std::string &picotoolExe,
                                        bool *responded = nullptr);

struct TargetBoardIdentity {
  std::string boardName;
  std::vector<std::string> layers; // All layer names in ResolvedHardware::chain()
  std::string deviceName;          // ResolvedHardware::layerName(HardwareKind::Device)
  std::vector<std::string> usbIds; // Uppercase "VID:PID"
};

enum class BoardCheckStatus {
  Matched,
  Mismatch,
  Inconclusive,
};

struct BoardCheckResult {
  BoardCheckStatus status = BoardCheckStatus::Inconclusive;
  std::string message;
  std::optional<ProbedDevice> matchedDevice;
};

// Extracts board/device identity from resolved hardware metadata.
TargetBoardIdentity targetIdentityFromHardware(const ResolvedHardware &hw);

// Compares the target board/device against probed connected devices.
// - Matched: a connected device matches the target (or requestedPort matches).
// - Mismatch: connected device(s) (or requestedPort) positively identify as a
//   different board/device and no connected device matches the target.
// - Inconclusive: cannot determine (e.g. no identifiable devices connected,
//   or an unknown USB-serial adapter).
BoardCheckResult checkConnectedBoard(const TargetBoardIdentity &target,
                                     const std::vector<ProbedDevice> &connected,
                                     const std::string &requestedPort = "");

// Probes connected devices and verifies that the right board is connected
// before flashing whenever identification is possible. Returns false and
// writes an error to `err` on a confirmed mismatch; returns true on match,
// inconclusive result, or when opts.noBoardCheck is set.
bool verifyConnectedBoardForFlash(const ResolvedHardware &hw,
                                  const BoardBuildOptions &opts,
                                  const std::string &strideRoot,
                                  std::ostream &out, std::ostream &err);

} // namespace strd

#endif // STRIDEC_DEVICE_PROBE_HPP
