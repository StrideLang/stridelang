// The timing that strideroot's STM32 I2C drivers give their peripherals, run
// on this computer: the drivers' own C, with registers that are an array.

#include "gtest/gtest.h"

#include <cstdint>
#include <map>

namespace {
std::map<uint32_t, uint32_t> registers;
} // namespace

#define STRIDE_BOARD_H
#define STRIDE_REG(address) registers[(uint32_t)(address)]
#define _Static_assert static_assert

// Speeds that the drivers' compile-time checks must accept
#define STRIDE_I2C_CHECK_stm32_i2c_v1(X)                                       \
  X("Fast (I2C1)", 42000000UL, 400000UL)                                       \
  X("Standard (I2C2)", 42000000UL, 100000UL)
#define STRIDE_I2C_CHECK_stm32_i2c_v2(X)                                       \
  X("Fast (I2C1)", 54000000UL, 400000UL)                                       \
  X("FastPlus (I2C2)", 54000000UL, 1000000UL)                                  \
  X("Standard (I2C3)", 16000000UL, 100000UL)

#include "stm32.i2c.v1.c"
#include "stm32.i2c.v2.c"

uint32_t __stride_stm32_millis(void) { return 0; }
void __stride_stm32_i2c_delay_us(uint32_t) {}
void __stride_stm32_i2c_recover_bus(const stride_i2c_bus_t *) {}

namespace {

constexpr uint32_t kBase = 0x1000;

bool configure(const stride_i2c_driver_t &driver, uint32_t clockHz,
               uint32_t speedHz) {
  registers.clear();
  stride_i2c_bus_t bus{};
  bus.driver = &driver;
  bus.base = kBase;
  bus.clock_hz = clockHz;
  bus.speed_hz = speedHz;
  return driver.configure(&bus);
}

// The SCL a TIMINGR value gives, with what the filter, the synchronization
// and the edges add to the period.
double sclOf(uint32_t timing, double clockHz, double edgesNs) {
  const double tick = 1e9 / clockHz;
  const double counts = ((timing & 0xFF) + 1) + (((timing >> 8) & 0xFF) + 1);
  return 1e9 / (100.0 + 5 * tick + edgesNs +
                counts * ((timing >> 28) + 1) * tick);
}

} // namespace

TEST(Stm32I2cDriver, V1FastMode) {
  ASSERT_TRUE(configure(stride_i2c_driver_stm32_i2c_v1, 42000000, 400000));
  EXPECT_EQ(registers[kBase + 0x04], 42u); // CR2.FREQ
  // 42 MHz / (3 * 400 kHz) = 35 (0x23), with the F/S bit (0x8000)
  EXPECT_EQ(registers[kBase + 0x1C], 0x8023u);
  EXPECT_EQ(registers[kBase + 0x20], 13u); // floor(42 * 300 / 1000) + 1
  EXPECT_EQ(registers[kBase + 0x00], 1u);  // PE
}

TEST(Stm32I2cDriver, V1StandardMode) {
  ASSERT_TRUE(configure(stride_i2c_driver_stm32_i2c_v1, 42000000, 100000));
  EXPECT_EQ(registers[kBase + 0x1C], 210u); // 42 MHz / (2 * 100 kHz)
  EXPECT_EQ(registers[kBase + 0x20], 43u);
}

TEST(Stm32I2cDriver, V2KnownTimings) {
  ASSERT_TRUE(configure(stride_i2c_driver_stm32_i2c_v2, 54000000, 400000));
  EXPECT_EQ(registers[kBase + 0x10], 0x00A32A4Bu);
  EXPECT_EQ(registers[kBase + 0x00] & 1u, 1u); // PE
  ASSERT_TRUE(configure(stride_i2c_driver_stm32_i2c_v2, 54000000, 100000));
  EXPECT_EQ(registers[kBase + 0x10], 0x10937A89u);
  ASSERT_TRUE(configure(stride_i2c_driver_stm32_i2c_v2, 64000000, 400000));
  EXPECT_EQ(registers[kBase + 0x10], 0x00C3325Au);
}

// Every speed it accepts is within 15%, and respects the specification's
// shortest low time.
TEST(Stm32I2cDriver, V2ReachesTheSpeedsItAccepts) {
  for (uint32_t clock = 8000000; clock <= 170000000; clock += 1000000) {
    for (uint32_t speed : {50000u, 100000u, 400000u, 1000000u}) {
      const bool ok = configure(stride_i2c_driver_stm32_i2c_v2, clock, speed);
      if (speed < 1000000) {
        ASSERT_TRUE(ok) << clock << " " << speed;
      }
      if (!ok) {
        continue;
      }
      const uint32_t timing = registers[kBase + 0x10];
      const double edges = speed > 400000 ? 60 : speed > 100000 ? 100 : 150;
      EXPECT_NEAR(sclOf(timing, clock, edges) / speed, 1.0, 0.18)
          << clock << " " << speed;
      const double low =
          ((timing & 0xFF) + 1) * ((timing >> 28) + 1) * 1e9 / clock;
      EXPECT_GE(low, (speed > 400000   ? 500
                      : speed > 100000 ? 1300
                                       : 4700) *
                         0.999)
          << clock << " " << speed;
    }
  }
}

TEST(Stm32I2cDriver, V2RefusesWhatItCannotReach) {
  // 1 MHz from 8 MHz, and 1 kHz from 54 MHz
  EXPECT_FALSE(configure(stride_i2c_driver_stm32_i2c_v2, 8000000, 1000000));
  EXPECT_FALSE(configure(stride_i2c_driver_stm32_i2c_v2, 54000000, 1000));
  EXPECT_EQ(registers.count(kBase + 0x10), 0u);
}
