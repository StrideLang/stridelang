#pragma once

// What the STM32 runtime needs to know about a board, resolved from the
// board's and device's Stride data (`clockTree`, `clockSettings`,
// `clockSequence`, `console`, `peripherals`, `ports`), validated, and written
// as stride_board.h.
//
// Nothing here knows a clock controller: the device's clock tree gives the
// frequencies, and its clockSequence the register writes and waits that
// start them, which the runtime runs in order. See doc/clocking.md in
// strideroot.

#include "stride/stridegen/clocktree.hpp"

#include <cstdint>
#include <string>

namespace strd {

class ResolvedHardware;

struct Stm32Clocks {
  ClockTreeResult tree;  // every node's frequency
  ClockStartPlan start;  // the register operations that start them
  int64_t coreHz = 0;    // the coreClock node's frequency, == `clock`
};

struct Stm32ConsolePin {
  std::string label;
  int64_t portBase = 0;
  int bit = 0;
  int64_t enableRegister = 0;
  int enableBit = 0;
};

struct Stm32Console {
  bool present = false;
  std::string peripheral;
  int64_t base = 0;
  bool usartV1 = false; // STM32F1/F2/F4 USART (SR/DR); else F7/G0/L4/H7 (ISR/RDR/TDR)
  std::string clock;    // the clockTree node that clocks it
  int64_t clockHz = 0;
  int64_t enableRegister = 0;
  int enableBit = 0;
  int64_t baud = 115200;
  int64_t alternateFunction = 0;
  Stm32ConsolePin tx, rx;
};

struct Stm32Board {
  std::string cpu;
  std::string fpu; // empty: no FPU
  int64_t flashBytes = 0;
  int64_t ramBytes = 0;
  Stm32Clocks clock;
  Stm32Console console;
  // Peripheral clocks (console, I2C) that come through a crystal the board
  // fits only on a condition, besides the core clock's own (clock.tree).
  std::vector<std::string> warnings;
};

// False with a message naming the board and property when the data is
// missing or describes something the hardware can't do.
bool resolveStm32Board(const ResolvedHardware &hw, Stm32Board &out,
                       std::string &error);

// The header the runtime is compiled with (-include stride_board.h).
std::string stm32BoardHeader(const ResolvedHardware &hw,
                             const Stm32Board &board);

} // namespace strd
