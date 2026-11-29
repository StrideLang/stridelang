#ifndef STRIDEC_COMMAND_FLASHER_HPP
#define STRIDEC_COMMAND_FLASHER_HPP

// A `commandFlasher` (package Flasher in strideroot) is a flashing tool
// described only by data: its program and a command line template. Nothing
// here knows a tool, a chip or a board.

#include "stride/stridegen/hardwareresolver.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace strd {

// What a template's {placeholders} can name besides the entry's own values.
struct FlashInputs {
  std::filesystem::path elf;
  std::filesystem::path hex;
  std::filesystem::path bin;
  std::filesystem::path uf2;
  std::string port; // empty until the port is found
  std::string cpu;
  std::string board;
};

// The entity type of a command flasher entry.
inline constexpr const char *kCommandFlasherKind = "commandFlasher";

bool isCommandFlasher(const Flasher &flasher);

// The name `stride flash --upload-method` and target.json use for it: the
// entry's name in lower case, e.g. "esptool" for `commandFlasher Esptool`.
std::string commandFlasherRunner(const Flasher &flasher);

// The board's command flasher that `method` names: by runner name or by its
// `program`, ignoring case.
std::optional<Flasher> findCommandFlasher(const ResolvedHardware &hw,
                                          const std::string &method);

// Whether its arguments use {port}, so a serial port must be found first.
bool commandFlasherNeedsPort(const Flasher &flasher);

// The entry's `arguments` with each {name} replaced:
//   {elf} {hex} {bin} {uf2}  the firmware files (they must exist)
//   {port} {cpu} {board}     from `inputs`
//   {<key>}                  a key of the entry's `values` record, else any
//                            other property of the entry
// "{{" and "}}" are literal braces. On failure, returns false and says which
// placeholder couldn't be filled.
bool expandCommandFlasherArguments(const Flasher &flasher,
                                   const FlashInputs &inputs,
                                   std::vector<std::string> &args,
                                   std::string &error);

} // namespace strd

#endif // STRIDEC_COMMAND_FLASHER_HPP
