#pragma once

#include "stride/parser/ast.h"

#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace strd {

class ResolvedHardware;

struct BoardSpec {
  std::string platformName;
  std::string boardName;
  std::string frameworkName;
  std::string frameworkVersion;
};

struct BoardBuildOptions {
  std::string inputFile;
  std::string outputFile; // .hex or .elf; empty derives from inputFile
  std::string buildDir;   // optional intermediate dir; empty creates beside output or temp
  std::string strideRoot;
  std::string systemOverride;
  std::string boardOverride;
  std::vector<std::string> includeDirs;
  std::vector<std::string> featureToggles;
  std::vector<std::string> disabledFeatures;
  bool noDefaultFeatures = false;
  std::string serialPort;
  std::string uploadMethod;   // optional override ("picotool", "openocd", "swd", "probe-rs", "auto", ...)
  std::string probeInterface; // optional OpenOCD interface override (e.g. "interface/cmsis-dap.cfg")
  bool useProbe = false;      // true when --probe or --probe-interface is passed
  bool upload = false;
  bool noMonitor = false;
  bool monitor = false;
  int monitorBaud = 0;
  bool noPrompt = false;
  bool noBoardCheck = false;  // skip pre-flash connected board verification
  bool verbose = false;
  bool strict = false;
  // Run CodeValidator after resolving; --no-validate turns it off
  bool validate = true;
  // Emit runtime bounds checks on dynamic array accesses; --no-bounds-check turns them off
  bool boundsCheck = true;
  int optimizationLevel = 2;
  // Desktop: the CMake project written next to the program
  std::string projectDir; // empty: <program>_desktop beside the source
  bool library = false;   // a static library instead of an executable
  bool noProject = false; // only the object, header and manifest
};

struct SerialDeviceInfo {
  std::string port;
  std::string vidPid; // e.g. "2341:0043" when available
};

struct TargetDescriptor {
  std::string kind;      // "embedded" or "desktop"
  std::string system;    // e.g. "AVR", "Desktop"
  std::string board;     // e.g. "ArduinoUno" or "Host"
  std::string framework; // e.g. "AVR", "Desktop"
  std::string triple;    // e.g. "avr" or host triple
  std::string cpu;       // e.g. "atmega328p" or "generic"
  std::string artifact;  // .elf or desktop executable/object
  std::string hex;       // .hex (embedded, if applicable)
  std::string flashRunner = "none"; // "avrdude", "arduino-cli", "openocd", "probe-rs", "picotool", "none"
  std::string port;
  int64_t baud = 115200;
  std::string monitorType = "stdio"; // "serial", "rtt", "stdio"
  std::string debugAdapter = "none"; // "cppvsdbg", "cppdbg", "lldb", "cortex-debug", "probe-rs", "avr-gdb", "none"
  std::string chip;
  std::string svd;
};

// Inspects the .stride file's `use <System> version <ver> on <Board>` node.
// Returns true if a hardware board/device target is present on the system node.
bool inspectProgramBoard(const std::string &inputFile,
                         const std::string &strideRoot,
                         const std::string &boardOverride,
                         BoardSpec &outSpec, std::string &errorMsg);

bool inspectProgramBoard(const BoardBuildOptions &opts, BoardSpec &outSpec,
                         std::string &errorMsg);

// Generates stride_board.h contents for an AVR (or port-mapped) board.
std::string generateBoardHeader(const ResolvedHardware &hw,
                                std::string &errorMsg,
                                const ASTNode &resolvedTree = nullptr);

// Generates stride_pico_board.h contents for a Pico (RP2040/RP2350) board.
std::string generatePicoBoardHeader(const ResolvedHardware &hw,
                                    std::string &errorMsg,
                                    const ASTNode &resolvedTree = nullptr);

// Locates an AVR toolchain executable (e.g. "avr-gcc", "avr-objcopy",
// "avr-size", "avrdude") in PATH, ToolManager configs, or Arduino15 tools.
std::string findAvrTool(const std::string &toolName,
                        const std::string &strideRoot);

// Enumerates active serial ports on the host (with USB VID:PID when available).
std::vector<SerialDeviceInfo> enumerateSerialDevices();

// Attempts to detect an attached USB serial port matching the board's `usb`
// VID:PID entries. Returns empty string and sets errorMsg if not found.
std::string detectBoardSerialPort(const ResolvedHardware &hw,
                                  std::string &errorMsg);

// Resolves a normalized TargetDescriptor for either an embedded board program
// or a desktop/JIT program.
bool inspectTargetDescriptor(const BoardBuildOptions &opts,
                             TargetDescriptor &outDesc, std::string &errorMsg);

// Serializes a TargetDescriptor to JSON.
std::string targetDescriptorToJson(const TargetDescriptor &desc);

// End-to-end build (.stride -> .o -> runtime .o -> .elf -> .hex) and optional
// upload via the board's configured upload runner.
bool buildBoardFirmware(const BoardBuildOptions &opts,
                        std::ostream &out = std::cout,
                        std::ostream &err = std::cerr);

// Dispatches firmware upload to the runner configured in the board's
// `upload.method` block (avrdude, arduino-cli, openocd, probe-rs, picotool, none).
bool uploadFirmwareWithRunner(const ResolvedHardware &hw,
                              const std::string &cpu,
                              const BoardBuildOptions &opts,
                              const std::filesystem::path &elfPath,
                              const std::filesystem::path &hexPath,
                              std::ostream &out = std::cout,
                              std::ostream &err = std::cerr);

// A fuse byte avrdude wrote with `-U <fuse>:r:<file>:h` ("0xff"), from the
// file's text. nullopt when it isn't one.
std::optional<uint8_t> parseAvrdudeFuseRead(const std::string &text);

// The runner `stride flash` uses: --upload-method, else with --probe the
// first `flashers` entry that uses a debug probe, else the board's
// `defaultFlasher` (or its first entry). Runner names: openocd, probe-rs,
// picotool, avrdude, arduino-cli, none. Empty when the board has none.
std::string resolveFlashMethod(const ResolvedHardware &hw,
                               const BoardBuildOptions &opts);

// Flashes an ELF over SWD with the board's `openocd OpenOCD` flasher
// (interface, target or boardScript, transport, speed, verify, reset). Finds
// OpenOCD, or downloads it from the entry's `download`. The only OpenOCD
// flash path: uploadFirmwareWithRunner calls it too.
bool flashWithOpenOcd(const ResolvedHardware &hw,
                      const std::filesystem::path &elfPath,
                      const BoardBuildOptions &opts,
                      const std::string &strideRoot,
                      std::ostream &out = std::cout,
                      std::ostream &err = std::cerr);

// Builds a desktop/JIT target (emits object + C header + .target.json).
bool buildDesktopTarget(const BoardBuildOptions &opts,
                        std::ostream &out = std::cout,
                        std::ostream &err = std::cerr);

void printBoardBuildHelp(std::ostream &os, bool upload);

// The 'stride build' (upload = false) and 'stride flash' (upload = true)
// commands: parses their arguments and runs buildBoardFirmware. This is the
// only command line that builds or uploads firmware.
int runBoardBuild(const std::vector<std::string> &args,
                  const std::string &strideRoot, bool upload,
                  std::ostream &out = std::cout,
                  std::ostream &err = std::cerr);

int runBoardMonitor(const BoardBuildOptions &opts,
                    std::ostream &out = std::cout,
                    std::ostream &err = std::cerr);

// Unified 'stride build', 'stride flash', and 'stride run' dispatcher that
// supports both embedded board targets and desktop/JIT targets.
int runUnifiedCommand(const std::vector<std::string> &args,
                      const std::string &strideRoot, const std::string &mode,
                      std::ostream &out = std::cout,
                      std::ostream &err = std::cerr);

// Implements 'stride devices [--json]'.
std::string findInstalledOpenOcd(const std::string &strideRoot);
std::string findInstalledPicotool(const std::string &strideRoot);

int runDevicesCommand(const std::vector<std::string> &args, std::ostream &out,
                      std::ostream &err = std::cerr);
int runDevicesCommand(const std::vector<std::string> &args,
                      const std::string &strideRoot,
                      std::ostream &out = std::cout,
                      std::ostream &err = std::cerr);

// Implements 'stride debug-config [--json] <file.stride>'.
int runDebugConfigCommand(const std::vector<std::string> &args,
                          const std::string &strideRoot,
                          std::ostream &out = std::cout,
                          std::ostream &err = std::cerr);

// Implements 'stride check-registers [--list] [--file <svd>] [<Device|Board>...]':
// compares each device's clock register fields with its vendor's register
// description (doc/clocking.md).
int runCheckRegistersCommand(const std::vector<std::string> &args,
                             const std::string &strideRoot,
                             std::ostream &out = std::cout,
                             std::ostream &err = std::cerr);

// Implements 'stride devicegen [--check] [<source.stride>...]': writes each
// device file from its source in hardware/<family>/sources/ and the vendor
// register description the source names (doc/clocking.md, "Generated device
// files"). --check writes nothing and fails when a file differs.
int runDevicegenCommand(const std::vector<std::string> &args,
                        const std::string &strideRoot,
                        std::ostream &out = std::cout,
                        std::ostream &err = std::cerr);

} // namespace strd
