#include "stridec/device_probe.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace {

std::vector<strd::BoardCatalogEntry> makeSampleCatalog() {
  return {
      {"ArduinoMega2560", "ATmega2560", {"AVR"}, {"2341:0010", "1A86:7523"}, ""},
      {"ArduinoUno", "ATmega328P", {"AVR"}, {"2341:0043", "1A86:7523"}, ""},
      {"NucleoF767ZI", "STM32F767ZI", {"STM32F7"}, {"0483:374B", "0483:374E"}, ""},
      {"NucleoG0B1RE", "STM32G0B1RE", {"STM32G0"}, {"0483:374B"}, ""},
      {"RaspberryPiPico", "RP2040", {"Pico"}, {"2E8A:0003", "2E8A:000A"}, ""},
      {"RaspberryPiPico2", "RP2350", {"Pico"}, {"2E8A:000F", "2E8A:0009"}, ""},
      {"STM32F4Discovery", "STM32F407VG", {"STM32F4"}, {"0483:3748", "0483:374B"}, ""},
      {"STM32F746GDiscovery", "STM32F746NG", {"STM32F7"}, {"0483:374B"}, ""},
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

TEST(DeviceProbeTest, IdentifiesStm32FromOpenOcdMdwOutput) {
  // Cortex-M0+ (PartNo 0xC60) + STM32G0B1 (DEV_ID 0x467 at 0x40015800)
  const std::string g0Out =
      "0xE000ED00: 410CC601 \n"
      "0x40015800: 20006467 \n"
      "0xE0042000: 00000000 \n";
  EXPECT_EQ(strd::identifyStm32FromOpenOcdOutput(g0Out), "STM32G0B1RE");

  // Cortex-M4 (PartNo 0xC24) + STM32F407 (DEV_ID 0x413 at 0xE0042000)
  const std::string f4Out =
      "0xE000ED00: 410FC241 \n"
      "0x40015800: 00000000 \n"
      "0xE0042000: 10076413 \n";
  EXPECT_EQ(strd::identifyStm32FromOpenOcdOutput(f4Out), "STM32F407VG");

  // Cortex-M7 (PartNo 0xC27) + STM32F746 (DEV_ID 0x449 at 0xE0042000)
  const std::string f746Out =
      "0xE000ED00: 411FC270 \n"
      "0xE0042000: 10016449 \n";
  EXPECT_EQ(strd::identifyStm32FromOpenOcdOutput(f746Out), "STM32F746NG");

  // Cortex-M7 (PartNo 0xC27) + STM32F767 (DEV_ID 0x451 at 0xE0042000)
  const std::string f767Out =
      "0xE000ED00: 411FC270 \n"
      "0xE0042000: 10006451 \n";
  EXPECT_EQ(strd::identifyStm32FromOpenOcdOutput(f767Out), "STM32F767ZI");
}

TEST(DeviceProbeTest, IdentifiesPicoFromPicotoolOutput) {
  EXPECT_EQ(strd::identifyPicoFromPicotoolOutput(
                "Program Information\n  chip: RP2040\n"),
            "RP2040");
  EXPECT_EQ(strd::identifyPicoFromPicotoolOutput(
                "Device Information\n  type: RP2350\n"),
            "RP2350");
  EXPECT_EQ(strd::identifyPicoFromPicotoolOutput("No accessible RP-series devices"),
            "");
}

TEST(DeviceProbeTest, LoadsBoardCatalogFromStrideRoot) {
  std::filesystem::path root =
      std::filesystem::path(STRIDELANG_TESTS_SOURCE_DIR)
          .lexically_normal()
          .parent_path()
          .parent_path()
          .parent_path()
          .parent_path() /
      "strideroot";
  if (!std::filesystem::exists(root / "hardware")) {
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
}

} // namespace
