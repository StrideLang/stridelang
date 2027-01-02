// Unit tests for what stride_board.h tells the STM32 I2C drivers about a
// board's buses (stm32_i2c_driver_test.cpp tests what the drivers make of it),
// and lazy bus activation in resolveStm32Board / stm32BoardHeader.

#include "gtest/gtest.h"

#include "stride/stridegen/hardwareresolver.hpp"
#include "stride/utils/astfunctions.h"
#include "stridec/stm32_board.hpp"

#include <filesystem>
#include <set>
#include <string>

using namespace strd;

namespace {

std::string portableI2cExampleDir() {
  std::filesystem::path root = ASTFunctions::getDefaultStrideRoot();
  return (root / "examples" / "PortableI2c").generic_string();
}

} // namespace

TEST(Stm32I2cBoard, F4DiscoveryBusAndLazyActivation) {
  HardwareResolver resolver(ASTFunctions::getDefaultStrideRoot());
  resolver.addSearchDirectory(portableI2cExampleDir());

  std::string err;
  auto hw = resolver.resolve("STM32F4", "I2cRigSTM32F4Discovery", &err);
  ASSERT_TRUE(hw.has_value()) << err;

  // Mark only SensorBus active; AudioI2c must stay inactive while preserving
  // busId indices (AudioI2c=0, SensorBus=1).
  std::set<std::string> active = {"SensorBus"};
  Stm32Board board;
  ASSERT_TRUE(resolveStm32Board(*hw, board, err, &active)) << err;

  ASSERT_EQ(board.i2cBuses.size(), 2u);
  EXPECT_EQ(board.i2cBuses[0].name, "AudioI2c");
  EXPECT_FALSE(board.i2cBuses[0].active);

  const auto &sensor = board.i2cBuses[1];
  EXPECT_EQ(sensor.name, "SensorBus");
  EXPECT_TRUE(sensor.active);
  EXPECT_EQ(sensor.ip, "stm32.i2c.v1");
  EXPECT_EQ(sensor.clockHz, 42000000);
  EXPECT_EQ(sensor.speedHz, 400000);

  const std::string header = stm32BoardHeader(*hw, board);
  EXPECT_NE(header.find("#define STRIDE_I2C_COUNT 2"), std::string::npos);
  EXPECT_NE(header.find("#define STRIDE_I2C_DRIVERS(X) X(stm32_i2c_v1)\n"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("#define STRIDE_I2C_CHECK_stm32_i2c_v1(X) \\\n"
                        "  X(\"SensorBus ("),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("UL, 42000000UL, 400000UL, 0x"), std::string::npos)
      << header;
  EXPECT_NE(header.find("AudioI2c (not used) */ UNUSED_BUS()"),
            std::string::npos)
      << header;
}

TEST(Stm32I2cBoard, F746DiscoveryBus) {
  HardwareResolver resolver(ASTFunctions::getDefaultStrideRoot());
  resolver.addSearchDirectory(portableI2cExampleDir());

  std::string err;
  auto hw = resolver.resolve("STM32F7", "I2cRigSTM32F746GDiscovery", &err);
  ASSERT_TRUE(hw.has_value()) << err;

  std::set<std::string> active = {"SensorBus"};
  Stm32Board board;
  ASSERT_TRUE(resolveStm32Board(*hw, board, err, &active)) << err;

  ASSERT_EQ(board.i2cBuses.size(), 1u);
  const auto &sensor = board.i2cBuses[0];
  EXPECT_EQ(sensor.name, "SensorBus");
  EXPECT_TRUE(sensor.active);
  EXPECT_EQ(sensor.ip, "stm32.i2c.v2");
  EXPECT_EQ(sensor.clockHz, 54000000);
  EXPECT_EQ(sensor.speedHz, 400000);

  const std::string header = stm32BoardHeader(*hw, board);
  EXPECT_NE(header.find("#define STRIDE_I2C_COUNT 1"), std::string::npos);
}
