#include "stridec/device_probe.hpp"
#include "stride/utils/astfunctions.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace {

std::vector<strd::BoardCatalogEntry> makeSampleCatalog() {
  const strd::DebugId g0{0x40015800, 0xFFF, 0x467};
  const strd::DebugId f4{0xE0042000, 0xFFF, 0x413};
  const strd::DebugId f746{0xE0042000, 0xFFF, 0x449};
  const strd::DebugId f76x{0xE0042000, 0xFFF, 0x451};
  return {
      {"ArduinoMega2560", "ATmega2560", {"AVR"}, {"2341:0010", "1A86:7523"}, ""},
      {"ArduinoUno", "ATmega328P", {"AVR"}, {"2341:0043", "1A86:7523"}, ""},
      {"NucleoF767ZI", "STM32F767ZI", {"STM32F7"}, {"0483:374B", "0483:374E"}, "", f76x, {"probeRs"}},
      {"NucleoG0B1RE", "STM32G0B1RE", {"STM32G0"}, {"0483:374B"}, "", g0, {"probeRs"}},
      {"RaspberryPiPico", "RP2040", {"Pico"}, {"2E8A:0003", "2E8A:000A"}, "", {}, {"picotool"}},
      {"RaspberryPiPico2", "RP2350", {"Pico"}, {"2E8A:000F", "2E8A:0009"}, "", {}, {"picotool"}},
      {"STM32F4Discovery", "STM32F407VG", {"STM32F4"}, {"0483:3748", "0483:374B"}, "", f4, {"probeRs"}},
      {"STM32F746GDiscovery", "STM32F746NG", {"STM32F7"}, {"0483:374B"}, "", f746, {"probeRs"}},
  };
}

TEST(DeviceProbeTest, UniqueUsbMatchConfirmsBoard) {
  const auto catalog = makeSampleCatalog();
  const std::vector<strd::SerialDeviceInfo> serials = {{"COM3", "2341:0043"}};
  const std::vector<strd::UsbDeviceInfo> usbs = {{"2341:0043", "COM3", "Arduino Uno"}};

  const auto matched = strd::matchConnectedDevices(serials, usbs, catalog);
  ASSERT_EQ(matched.size(), 1u);
  EXPECT_EQ(matched[0].port, "COM3");
  EXPECT_EQ(matched[0].vidPid, "2341:0043");
  EXPECT_TRUE(matched[0].confirmed);
  EXPECT_EQ(matched[0].device, "ATmega328P");
  EXPECT_EQ(matched[0].probeMethod, "usb");
  ASSERT_EQ(matched[0].boards.size(), 1u);
  EXPECT_EQ(matched[0].boards[0], "ArduinoUno");
}

TEST(DeviceProbeTest, NonSerialBootSelUsbDeviceIsIncluded) {
  const auto catalog = makeSampleCatalog();
  const std::vector<strd::SerialDeviceInfo> serials = {};
  const std::vector<strd::UsbDeviceInfo> usbs = {{"2E8A:0003", "", "RP2 Boot"}};

  const auto matched = strd::matchConnectedDevices(serials, usbs, catalog);
  ASSERT_EQ(matched.size(), 1u);
  EXPECT_EQ(matched[0].kind, "usb");
  EXPECT_TRUE(matched[0].port.empty());
  EXPECT_TRUE(matched[0].confirmed);
  EXPECT_EQ(matched[0].device, "RP2040");
  ASSERT_EQ(matched[0].boards.size(), 1u);
  EXPECT_EQ(matched[0].boards[0], "RaspberryPiPico");
}

TEST(DeviceProbeTest, SharedStLinkVidPidListsCandidatesUntilProbed) {
  const auto catalog = makeSampleCatalog();
  const std::vector<strd::SerialDeviceInfo> serials = {{"COM6", "0483:374B"}};
  const std::vector<strd::UsbDeviceInfo> usbs = {{"0483:374B", "COM6", "STLink"}};

  auto matched = strd::matchConnectedDevices(serials, usbs, catalog);
  ASSERT_EQ(matched.size(), 1u);
  EXPECT_FALSE(matched[0].confirmed);
  EXPECT_EQ(matched[0].boards.size(), 4u);

  strd::applyProbedDeviceMatch(matched, "STM32G0B1RE", "openocd", catalog, "0483:");
  EXPECT_TRUE(matched[0].confirmed);
  EXPECT_EQ(matched[0].device, "STM32G0B1RE");
  EXPECT_EQ(matched[0].probeMethod, "openocd");
  ASSERT_EQ(matched[0].boards.size(), 1u);
  EXPECT_EQ(matched[0].boards[0], "NucleoG0B1RE");
  ASSERT_EQ(matched[0].platforms.size(), 1u);
  EXPECT_EQ(matched[0].platforms[0], "STM32G0");
}

TEST(DeviceProbeTest, IdentifiesDeviceByDebugId) {
  const auto catalog = makeSampleCatalog();
  // Cortex-M0+ (PartNo 0xC60) + STM32G0B1 (DEV_ID 0x467 at 0x40015800)
  const std::string g0Out =
      "0xE000ED00: 410CC601 \n"
      "0x40015800: 20006467 \n"
      "0xE0042000: 00000000 \n";
  EXPECT_EQ(strd::identifyDeviceByDebugId(g0Out, catalog), "STM32G0B1RE");

  // Cortex-M4 (PartNo 0xC24) + STM32F407 (DEV_ID 0x413 at 0xE0042000)
  const std::string f4Out =
      "0xE000ED00: 410FC241 \n"
      "0x40015800: 00000000 \n"
      "0xE0042000: 10076413 \n";
  EXPECT_EQ(strd::identifyDeviceByDebugId(f4Out, catalog), "STM32F407VG");

  // Cortex-M7 (PartNo 0xC27) + STM32F746 (DEV_ID 0x449 at 0xE0042000)
  const std::string f746Out =
      "0xE000ED00: 411FC270 \n"
      "0xE0042000: 10016449 \n";
  EXPECT_EQ(strd::identifyDeviceByDebugId(f746Out, catalog), "STM32F746NG");

  // Cortex-M7 (PartNo 0xC27) + STM32F767 (DEV_ID 0x451 at 0xE0042000)
  const std::string f767Out =
      "0xE000ED00: 411FC270 \n"
      "0xE0042000: 10006451 \n";
  EXPECT_EQ(strd::identifyDeviceByDebugId(f767Out, catalog), "STM32F767ZI");

  // A value no device declares, and no answer from the chip
  EXPECT_EQ(strd::identifyDeviceByDebugId("0xE0042000: 10006999\n", catalog),
            "");
  EXPECT_EQ(strd::identifyDeviceByDebugId("Error: no device\n", catalog), "");
}

// Nothing about a chip is known beforehand: a device of any maker is
// recognized by what its file declares.
TEST(DeviceProbeTest, IdentifiesAnyDeclaredDevice) {
  std::vector<strd::BoardCatalogEntry> catalog = {
      {"OtherBoard", "OtherChip", {"Other"}, {"0483:374B"}, "",
       strd::DebugId{0x10000130, 0xFFFFFFFF, 0x52840}, {"probeRs"}}};
  EXPECT_EQ(
      strd::identifyDeviceByDebugId("0x10000130: 00052840 \n", catalog),
      "OtherChip");
}

TEST(DeviceProbeTest, IdentifiesDeviceByNameInPicotoolOutput) {
  const auto catalog = makeSampleCatalog();
  EXPECT_EQ(strd::identifyDeviceByName("Program Information\n  chip: RP2040\n",
                                       "picotool", catalog),
            "RP2040");
  EXPECT_EQ(strd::identifyDeviceByName("Device Information\n  type: RP2350\n",
                                       "picotool", catalog),
            "RP2350");
  EXPECT_EQ(strd::identifyDeviceByName("No accessible RP-series devices",
                                       "picotool", catalog),
            "");
}

TEST(DeviceProbeTest, LoadsBoardCatalogFromStrideRoot) {
  // STRIDEROOT, or the places Stride looks for it: not a path next to these
  // sources, which a copy of stridelang inside another repo does not have
  const std::filesystem::path root = strd::ASTFunctions::getDefaultStrideRoot();
  if (root.empty() || !std::filesystem::exists(root / "hardware")) {
    GTEST_SKIP() << "strideroot/hardware not present at " << root;
  }

  const auto catalog = strd::loadBoardCatalog(root.string());
  EXPECT_FALSE(catalog.empty());
  auto it = std::find_if(catalog.begin(), catalog.end(),
                         [](const strd::BoardCatalogEntry &e) {
                           return e.boardName == "NucleoG0B1RE";
                         });
  ASSERT_NE(it, catalog.end());
  EXPECT_EQ(it->deviceName, "STM32G0B1RE");
  EXPECT_NE(std::find(it->usbIds.begin(), it->usbIds.end(), "0483:374B"),
            it->usbIds.end());

  // The identity of each board's chip comes from its device file
  ASSERT_TRUE(it->debugId.has_value());
  EXPECT_EQ(*it->debugId, (strd::DebugId{0x40015800, 0xFFF, 0x467}));
  EXPECT_EQ(strd::identifyDeviceByDebugId("0x40015800: 20006467 \n"
                                          "0xE0042000: 00000000 \n",
                                          catalog),
            "STM32G0B1RE");
  EXPECT_EQ(strd::identifyDeviceByDebugId("0xE0042000: 10076413 \n", catalog),
            "STM32F407VG");
  EXPECT_EQ(strd::identifyDeviceByDebugId("0xE0042000: 10016449 \n", catalog),
            "STM32F746NG");
  EXPECT_EQ(strd::identifyDeviceByDebugId("0xE0042000: 10006451 \n", catalog),
            "STM32F767ZI");
  EXPECT_EQ(strd::identifyDeviceByName("type: RP2350", "picotool", catalog),
            "RP2350");
}

TEST(DeviceProbeTest, BoardCheckMatchesExactAndRigOverlayBoards) {
  const auto catalog = makeSampleCatalog();
  const auto connected = strd::matchConnectedDevices(
      {{"COM3", "2341:0043"}}, {{"2341:0043", "COM3", "Arduino Uno"}}, catalog);

  strd::TargetBoardIdentity uno{
      "ArduinoUno", {"ArduinoUno", "ATmega328P", "AVR5"}, "ATmega328P",
      {"2341:0043", "1A86:7523"}};
  const auto exactRes = strd::checkConnectedBoard(uno, connected);
  EXPECT_EQ(exactRes.status, strd::BoardCheckStatus::Matched);
  ASSERT_TRUE(exactRes.matchedDevice.has_value());
  EXPECT_EQ(exactRes.matchedDevice->port, "COM3");

  // Project rig overlaying ArduinoUno still matches the connected Uno.
  strd::TargetBoardIdentity rig{
      "BlinkRig", {"BlinkRig", "ArduinoUno", "ATmega328P", "AVR5"}, "ATmega328P",
      {"2341:0043", "1A86:7523"}};
  const auto rigRes = strd::checkConnectedBoard(rig, connected);
  EXPECT_EQ(rigRes.status, strd::BoardCheckStatus::Matched);
}

TEST(DeviceProbeTest, BoardCheckDetectsWrongBoardMismatch) {
  const auto catalog = makeSampleCatalog();
  const auto connected = strd::matchConnectedDevices(
      {{"COM4", "2341:0010"}}, {{"2341:0010", "COM4", "Arduino Mega"}}, catalog);

  strd::TargetBoardIdentity uno{
      "ArduinoUno", {"ArduinoUno", "ATmega328P", "AVR5"}, "ATmega328P",
      {"2341:0043", "1A86:7523"}};
  const auto res = strd::checkConnectedBoard(uno, connected);
  EXPECT_EQ(res.status, strd::BoardCheckStatus::Mismatch);
  EXPECT_NE(res.message.find("ArduinoUno"), std::string::npos) << res.message;
  EXPECT_NE(res.message.find("ArduinoMega2560"), std::string::npos) << res.message;
}

TEST(DeviceProbeTest, BoardCheckDetectsPicoVsPico2Mismatch) {
  const auto catalog = makeSampleCatalog();
  const auto connected = strd::matchConnectedDevices(
      {}, {{"2E8A:0003", "", "RP2 Boot"}}, catalog);

  strd::TargetBoardIdentity pico2{
      "RaspberryPiPico2", {"RaspberryPiPico2", "RP2350", "CortexM33"}, "RP2350",
      {"2E8A:000F", "2E8A:0009"}};
  const auto res = strd::checkConnectedBoard(pico2, connected);
  EXPECT_EQ(res.status, strd::BoardCheckStatus::Mismatch);
  EXPECT_NE(res.message.find("RaspberryPiPico2"), std::string::npos) << res.message;
  EXPECT_NE(res.message.find("RaspberryPiPico"), std::string::npos) << res.message;
}

TEST(DeviceProbeTest, BoardCheckDistinguishesStm32BoardsAfterOpenOcdProbe) {
  const auto catalog = makeSampleCatalog();
  auto connected = strd::matchConnectedDevices(
      {{"COM6", "0483:374B"}}, {{"0483:374B", "COM6", "STLink"}}, catalog);
  strd::applyProbedDeviceMatch(connected, "STM32G0B1RE", "openocd", catalog,
                               "0483:");

  strd::TargetBoardIdentity g0{
      "NucleoG0B1RE", {"NucleoG0B1RE", "STM32G0B1RE", "CortexM0Plus"},
      "STM32G0B1RE", {"0483:374B"}};
  EXPECT_EQ(strd::checkConnectedBoard(g0, connected).status,
            strd::BoardCheckStatus::Matched);

  // Even though STM32F4Discovery shares ST-LINK VID:PID 0483:374B, the active
  // OpenOCD probe identified STM32G0B1RE, so flashing F4 must fail.
  strd::TargetBoardIdentity f4{
      "STM32F4Discovery", {"STM32F4Discovery", "STM32F407VG", "CortexM4"},
      "STM32F407VG", {"0483:3748", "0483:374B"}};
  const auto f4Res = strd::checkConnectedBoard(f4, connected);
  EXPECT_EQ(f4Res.status, strd::BoardCheckStatus::Mismatch);
  EXPECT_NE(f4Res.message.find("STM32F4Discovery"), std::string::npos)
      << f4Res.message;
  EXPECT_NE(f4Res.message.find("NucleoG0B1RE"), std::string::npos)
      << f4Res.message;
}

TEST(DeviceProbeTest, BoardCheckAllowsSharedStm32F76xSiliconIdcode) {
  const auto catalog = makeSampleCatalog();
  auto connected = strd::matchConnectedDevices(
      {{"COM6", "0483:374B"}}, {{"0483:374B", "COM6", "STLink"}}, catalog);
  // DEV_ID 0x451 is shared by STM32F767ZI and STM32F769BI (SaturnM7).
  strd::applyProbedDeviceMatch(connected, "STM32F767ZI", "openocd", catalog,
                               "0483:");

  strd::TargetBoardIdentity saturn{
      "SaturnM7", {"SaturnM7", "STM32F769BI", "CortexM7"}, "STM32F769BI", {},
      strd::DebugId{0xE0042000, 0xFFF, 0x451}};
  EXPECT_EQ(strd::checkConnectedBoard(saturn, connected).status,
            strd::BoardCheckStatus::Matched);
}

TEST(DeviceProbeTest, BoardCheckHandlesSharedVidPidAndUnknownAdapters) {
  const auto catalog = makeSampleCatalog();
  // CH340 clone (1A86:7523) is a candidate for both ArduinoUno and ArduinoMega2560.
  const auto ch340 = strd::matchConnectedDevices(
      {{"COM5", "1A86:7523"}}, {{"1A86:7523", "COM5", "USB-SERIAL CH340"}},
      catalog);

  strd::TargetBoardIdentity uno{
      "ArduinoUno", {"ArduinoUno", "ATmega328P", "AVR5"}, "ATmega328P",
      {"2341:0043", "1A86:7523"}};
  EXPECT_EQ(strd::checkConnectedBoard(uno, ch340).status,
            strd::BoardCheckStatus::Matched);

  strd::TargetBoardIdentity pico{
      "RaspberryPiPico", {"RaspberryPiPico", "RP2040", "CortexM0Plus"},
      "RP2040", {"2E8A:0003", "2E8A:000A"}};
  EXPECT_EQ(strd::checkConnectedBoard(pico, ch340).status,
            strd::BoardCheckStatus::Mismatch);

  // Unknown FTDI serial adapter cannot be identified -> Inconclusive (do not block).
  const auto unknown = strd::matchConnectedDevices(
      {{"COM9", "0403:6001"}}, {{"0403:6001", "COM9", "FT232R"}}, catalog);
  EXPECT_EQ(strd::checkConnectedBoard(uno, unknown).status,
            strd::BoardCheckStatus::Inconclusive);

  // No connected devices at all -> Inconclusive (allows interactive BOOTSEL wait).
  EXPECT_EQ(strd::checkConnectedBoard(pico, {}).status,
            strd::BoardCheckStatus::Inconclusive);
}

TEST(DeviceProbeTest, BoardCheckChecksRequestedPortSpecifically) {
  const auto catalog = makeSampleCatalog();
  const auto connected = strd::matchConnectedDevices(
      {{"COM3", "2341:0043"}, {"COM4", "2341:0010"}},
      {{"2341:0043", "COM3", "Arduino Uno"},
       {"2341:0010", "COM4", "Arduino Mega"}},
      catalog);

  strd::TargetBoardIdentity uno{
      "ArduinoUno", {"ArduinoUno", "ATmega328P", "AVR5"}, "ATmega328P",
      {"2341:0043", "1A86:7523"}};

  // Without --port, ArduinoUno is present among connected boards -> Matched.
  EXPECT_EQ(strd::checkConnectedBoard(uno, connected).status,
            strd::BoardCheckStatus::Matched);
  // With --port COM3 (the Uno) -> Matched.
  EXPECT_EQ(strd::checkConnectedBoard(uno, connected, "COM3").status,
            strd::BoardCheckStatus::Matched);
  // With --port COM4 (the Mega) -> Mismatch even though Uno is on COM3.
  const auto wrongPort = strd::checkConnectedBoard(uno, connected, "COM4");
  EXPECT_EQ(wrongPort.status, strd::BoardCheckStatus::Mismatch);
  EXPECT_NE(wrongPort.message.find("COM4"), std::string::npos)
      << wrongPort.message;
  // With --port COM99 (not in list) -> Inconclusive.
  EXPECT_EQ(strd::checkConnectedBoard(uno, connected, "COM99").status,
            strd::BoardCheckStatus::Inconclusive);
}

} // namespace
