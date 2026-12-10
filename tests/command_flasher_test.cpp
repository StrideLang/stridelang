// commandFlasher: a flashing tool described only by data (package Flasher).

#include "gtest/gtest.h"

#include "stride/parser/ast.h"
#include "stride/parser/declarationnode.h"
#include "stride/stridegen/hardwareresolver.hpp"
#include "stride/utils/astfunctions.h"
#include "stridec/board_builder.hpp"
#include "stridec/command_flasher.hpp"

#include <filesystem>
#include <fstream>

using namespace strd;

namespace {

std::filesystem::path makeTempDir(const std::string &name) {
  auto dir = std::filesystem::temp_directory_path() / name;
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  return dir;
}

void writeFile(const std::filesystem::path &path, const std::string &text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
}

// The first declaration in `code`, as a Flasher entry.
Flasher parseFlasher(const std::string &code) {
  auto dir = makeTempDir("stride_command_flasher_parse");
  auto file = dir / "flasher.stride";
  writeFile(file, code);
  ASTNode tree = AST::parseFile(file.string().c_str(), nullptr);
  EXPECT_NE(tree, nullptr);
  for (const auto &node : tree ? tree->getChildren() : std::vector<ASTNode>{}) {
    if (node && node->getNodeType() == AST::Declaration) {
      auto decl = std::static_pointer_cast<DeclarationNode>(node);
      return {decl->getName(), decl->getEntityType(), decl};
    }
  }
  ADD_FAILURE() << "no declaration in flasher.stride";
  return {};
}

} // namespace

TEST(CommandFlasher, ExpandsPlaceholdersFromBuildAndValues) {
  auto dir = makeTempDir("stride_command_flasher_expand");
  writeFile(dir / "app.elf", "elf");
  writeFile(dir / "app.bin", "bin");

  Flasher flasher = parseFlasher(R"(
commandFlasher Esptool {
    program: "esptool"
    arguments: ["--chip", "{chip}", "--port", "{port}", "--baud", "{baud}",
                "write_flash", "{appOffset}", "{bin}", "--name={board}-{cpu}",
                "{{literal}}"]
    values: { chip: "esp32" appOffset: "0x10000" baud: 460800 }
    prepare: "Hold BOOT"
}
)");
  EXPECT_TRUE(isCommandFlasher(flasher));
  EXPECT_EQ(commandFlasherRunner(flasher), "esptool");
  EXPECT_TRUE(commandFlasherNeedsPort(flasher));

  FlashInputs inputs;
  inputs.elf = dir / "app.elf";
  inputs.bin = dir / "app.bin";
  inputs.port = "COM7";
  inputs.cpu = "esp32";
  inputs.board = "DevKitC";
  std::vector<std::string> args;
  std::string error;
  ASSERT_TRUE(expandCommandFlasherArguments(flasher, inputs, args, error))
      << error;
  const std::vector<std::string> expected = {
      "--chip",      "esp32",
      "--port",      "COM7",
      "--baud",      "460800",
      "write_flash", "0x10000",
      inputs.bin.string(), "--name=DevKitC-esp32",
      "{literal}"};
  EXPECT_EQ(args, expected);
}

TEST(CommandFlasher, ReportsWhatItCannotFill) {
  auto dir = makeTempDir("stride_command_flasher_errors");
  FlashInputs inputs;
  inputs.elf = dir / "app.elf"; // never written

  std::vector<std::string> args;
  std::string error;

  Flasher missingValue = parseFlasher(R"(
commandFlasher Tool { program: "tool" arguments: ["{chip}"] }
)");
  EXPECT_FALSE(commandFlasherNeedsPort(missingValue));
  EXPECT_FALSE(expandCommandFlasherArguments(missingValue, inputs, args, error));
  EXPECT_NE(error.find("{chip}"), std::string::npos) << error;

  Flasher missingFile = parseFlasher(R"(
commandFlasher Tool { program: "tool" arguments: ["{elf}"] }
)");
  EXPECT_FALSE(expandCommandFlasherArguments(missingFile, inputs, args, error));
  EXPECT_NE(error.find("app.elf"), std::string::npos) << error;

  Flasher noPort = parseFlasher(R"(
commandFlasher Tool { program: "tool" arguments: ["-p", "{port}"] }
)");
  EXPECT_FALSE(expandCommandFlasherArguments(noPort, inputs, args, error));
  EXPECT_NE(error.find("serial port"), std::string::npos) << error;

  Flasher unclosed = parseFlasher(R"(
commandFlasher Tool { program: "tool" arguments: ["{chip"] }
)");
  EXPECT_FALSE(expandCommandFlasherArguments(unclosed, inputs, args, error));
  EXPECT_NE(error.find("unclosed"), std::string::npos) << error;
}

// The device states the program, the command line and the chip; the board
// adds only its baud rate. The two entries merge by name, and their `values`
// records key by key.
TEST(CommandFlasher, LayersMergeValuesKeyByKey) {
  auto dir = makeTempDir("stride_command_flasher_layers");
  writeFile(dir / "TestFlashDevice.stride", R"(
package TestFlashDevice

import ATmega328P
import Flasher

device TestFlashDevice {
    platform: AVR
    overlays: ATmega328P
    flashers: [
        commandFlasher Esptool {
            program: "esptool"
            arguments: ["--chip", "{chip}", "--baud", "{baud}"]
            values: { chip: "esp32" baud: 115200 }
        }
    ]
}
)");
  writeFile(dir / "TestFlashBoard.stride", R"(
package TestFlashBoard

import TestFlashDevice
import Flasher

hardwareBoard TestFlashBoard {
    platform: AVR
    overlays: TestFlashDevice
    flashers: [
        commandFlasher Esptool { values: { baud: 921600 } }
    ]
}
)");
  HardwareResolver resolver(ASTFunctions::getDefaultStrideRoot());
  resolver.addSearchDirectory(dir.generic_string());
  std::string error;
  auto hw = resolver.resolve("AVR", "TestFlashBoard", &error);
  ASSERT_TRUE(hw.has_value()) << error;

  auto flasher = findCommandFlasher(*hw, "esptool");
  ASSERT_TRUE(flasher.has_value());
  EXPECT_EQ(flasher->string("program"), "esptool");
  // By program as well as by name, in any case.
  EXPECT_TRUE(findCommandFlasher(*hw, "ESPTOOL").has_value());
  EXPECT_FALSE(findCommandFlasher(*hw, "avrdude").has_value());

  std::vector<std::string> args;
  ASSERT_TRUE(expandCommandFlasherArguments(*flasher, {}, args, error)) << error;
  const std::vector<std::string> expected = {"--chip", "esp32", "--baud",
                                             "921600"};
  EXPECT_EQ(args, expected);
}

// What avrdude writes for `-U lfuse:r:<file>:h`, read back before an AVR is
// flashed with a programmer that reads fuses (readsFuses: on).
TEST(AvrdudeFuses, ReadsTheHexFormat) {
  EXPECT_EQ(parseAvrdudeFuseRead("0xff\n"), std::optional<uint8_t>(0xFF));
  EXPECT_EQ(parseAvrdudeFuseRead("0xE2\r\n"), std::optional<uint8_t>(0xE2));
  EXPECT_EQ(parseAvrdudeFuseRead("  0x7 "), std::optional<uint8_t>(0x07));
  EXPECT_EQ(parseAvrdudeFuseRead(""), std::nullopt);
  EXPECT_EQ(parseAvrdudeFuseRead("ff"), std::nullopt);
  EXPECT_EQ(parseAvrdudeFuseRead("0x"), std::nullopt);
  EXPECT_EQ(parseAvrdudeFuseRead("0x1ff"), std::nullopt);
  EXPECT_EQ(parseAvrdudeFuseRead("0xfg"), std::nullopt);
}
