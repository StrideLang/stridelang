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

// How a debug probe recognizes a chip: the bits of a register it can read and
// what they hold, from the device's `debugId`. Chips can share one.
struct DebugId {
  uint32_t address = 0;
  uint32_t mask = 0;
  uint32_t value = 0;
};
inline bool operator==(const DebugId &a, const DebugId &b) {
  return a.address == b.address && a.mask == b.mask && a.value == b.value;
}

struct BoardCatalogEntry {
  std::string boardName;
  std::string deviceName;
  std::vector<std::string> platforms;
  std::vector<std::string> usbIds; // Uppercase "VID:PID"
  std::string meta;
  std::optional<DebugId> debugId;    // the device's
  std::vector<std::string> flashers; // the kinds it can be flashed with
};

struct ProbedDevice {
  std::string kind;        // "serial", "usb", or "probe"
  std::string port;        // e.g. "COM6" (empty for non-serial USB / SWD probe)
  std::string vidPid;      // Uppercase "VID:PID"
  std::string description; // Optional OS device description
  std::vector<std::string> boards;    // Candidate or confirmed board names
  std::string device;                 // Identified MCU/device if probed
  std::optional<DebugId> debugId;     // What a debug probe read, if one did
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

// The catalog's device whose debugId the output of OpenOCD's `mdw` shows
// (the first when several share it). Empty when none does, or when registers
// of different families both seem to match.
std::string identifyDeviceByDebugId(const std::string &output,
                                    const std::vector<BoardCatalogEntry> &catalog);

// The device that the output of a flasher's tool names ("chip: RP2040"), of
// those the catalog flashes with it.
std::string identifyDeviceByName(const std::string &output,
                                 const std::string &flasher,
                                 const std::vector<BoardCatalogEntry> &catalog);

// Full discovery: enumerates serial + USB devices, matches against the board
// catalog, and optionally runs non-destructive tool probes.
std::vector<ProbedDevice>
probeConnectedDevices(const ProbeOptions &opts,
                      std::ostream *verboseOut = nullptr);

// Runs `picotool info` and returns the device of the catalog it names, or an
// empty string if none is detected or picotool fails.
// When `responded` is non-null, sets it to true iff `picotool info` exited 0.
std::string probeDeviceWithPicotool(const std::string &picotoolExe,
                                    const std::vector<BoardCatalogEntry> &catalog,
                                    bool *responded = nullptr);

struct TargetBoardIdentity {
  std::string boardName;
  std::vector<std::string> layers; // All layer names in ResolvedHardware::chain()
  std::string deviceName;          // ResolvedHardware::layerName(HardwareKind::Device)
  std::vector<std::string> usbIds; // Uppercase "VID:PID"
  std::optional<DebugId> debugId;  // the device's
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
