#include "stridec/stm32_board.hpp"

#include "stride/stridegen/clocktree.hpp"
#include "stride/stridegen/hardwareresolver.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace strd {

namespace {

std::string hz(int64_t value) {
  char text[32];
  if (value != 0 && value % 1000000 == 0) {
    std::snprintf(text, sizeof(text), "%lld MHz", (long long)(value / 1000000));
  } else if (value != 0 && value % 1000 == 0) {
    std::snprintf(text, sizeof(text), "%lld kHz", (long long)(value / 1000));
  } else {
    std::snprintf(text, sizeof(text), "%lld Hz", (long long)value);
  }
  return text;
}

// The device's clock tree, evaluated, and the operations that start it.
bool resolveClock(const ResolvedHardware &hw, Stm32Clocks &clock,
                  std::string &error) {
  if (!hasClockTree(hw)) {
    error = hw.name() + " has no clockTree: its device must describe how its "
                        "clocks are made (library ClockTree.stride)";
    return false;
  }
  clock.tree = evaluateClockTree(hw);
  if (!clock.tree.ok) {
    error = clock.tree.error;
    return false;
  }
  if (!clock.tree.coreHz) {
    error = hw.name() + " has no coreClock: its device must name the node "
                        "the core runs from (coreClock: Hclk)";
    return false;
  }
  // The core clock every pass and backend uses; a layer that states `clock`
  // must agree with the tree.
  const CoreClock core = coreClock(hw);
  if (!core.hz) {
    error = core.error;
    return false;
  }
  clock.coreHz = *core.hz;
  if (!hw.hasProperty("clockSequence")) {
    error = hw.name() + " has no clockSequence: its device must say how the "
                        "runtime starts its clocks";
    return false;
  }
  clock.start = planClockStart(hw, clock.tree);
  if (!clock.start.ok) {
    error = clock.start.error;
    return false;
  }
  return true;
}

bool resolvePin(const ResolvedHardware &hw, const std::string &role,
                Stm32ConsolePin &pin, std::string &error) {
  pin.label = hw.recordString("console", role, "");
  auto boardPin = pin.label.empty() ? std::nullopt : hw.boardPin(pin.label);
  if (!boardPin) {
    error = hw.name() + ": console." + role +
            (pin.label.empty() ? " is missing"
                               : " names no pin of the board: " + pin.label);
    return false;
  }
  auto port = hw.gpioPort(boardPin->port);
  if (!port || !port->base || !port->enableRegister) {
    error = hw.name() + ": console." + role + " is on port " +
            boardPin->port +
            ", which needs a base address (gpioPort " + boardPin->port +
            " @ 0x...) and a clockGate: { register: bit: }";
    return false;
  }
  pin.portBase = *port->base;
  pin.bit = boardPin->bit;
  pin.enableRegister = *port->enableRegister;
  pin.enableBit = port->enableBit;
  return true;
}

bool resolveConsole(const ResolvedHardware &hw, const Stm32Clocks &clock,
                    Stm32Console &console, std::vector<std::string> &warnings,
                    std::string &error) {
  if (!hw.hasProperty("console")) {
    return true; // no console (or a board's console: none): Print goes nowhere
  }
  console.present = true;
  console.peripheral = hw.recordString("console", "peripheral", "");
  auto usart = hw.peripheral(console.peripheral);
  if (!usart) {
    error = hw.name() + ": console.peripheral " +
            (console.peripheral.empty() ? std::string("is missing")
                                        : console.peripheral +
                                              " is not in the device's "
                                              "peripherals");
    return false;
  }
  if (usart->kind != "uart" || !usart->base || !usart->enableRegister) {
    error = hw.name() + ": console.peripheral " + console.peripheral +
            " must be a uart with an address (@ 0x...) and an enable";
    return false;
  }
  // v3 (G0/G4/L5/H7) is v2 with a FIFO and a prescaler, both off at reset,
  // so the v2 driver runs it unchanged.
  if (usart->ip == "stm32.usart.v1") {
    console.usartV1 = true;
  } else if (usart->ip != "stm32.usart.v2" && usart->ip != "stm32.usart.v3") {
    error = hw.name() + ": the STM32 runtime has no console driver for " +
            console.peripheral + "'s ip \"" + usart->ip +
            "\" (it knows stm32.usart.v1, v2 and v3)";
    return false;
  }
  const PeripheralClock pclk =
      peripheralClock(hw, clock.tree, console.peripheral);
  if (!pclk.ok) {
    error = pclk.error;
    return false;
  }
  warnings.insert(warnings.end(), pclk.warnings.begin(), pclk.warnings.end());
  console.clock = pclk.node;
  console.clockHz = pclk.hz;
  console.base = *usart->base;
  console.enableRegister = *usart->enableRegister;
  console.enableBit = usart->enableBit;
  console.baud = hw.recordInt("console", "baud").value_or(115200);
  auto af = hw.recordInt("console", "select");
  if (!af || *af < 0 || *af > 15) {
    error = hw.name() + ": console.select must be the pins' alternate "
                        "function number, 0 to 15";
    return false;
  }
  console.alternateFunction = *af;
  if (console.baud <= 0 || console.clockHz / console.baud < 16) {
    error = hw.name() + ": " + console.peripheral + " can't run at " +
            std::to_string(console.baud) + " baud from " + pclk.node + " " +
            hz(console.clockHz);
    return false;
  }
  return resolvePin(hw, "tx", console.tx, error) &&
         resolvePin(hw, "rx", console.rx, error);
}

bool resolveNamedPin(const ResolvedHardware &hw, const std::string &context,
                     const std::string &label, Stm32ConsolePin &pin,
                     std::string &error) {
  pin.label = label;
  auto boardPin = label.empty() ? std::nullopt : hw.boardPin(label);
  if (!boardPin) {
    error = hw.name() + ": " + context +
            (label.empty() ? " is missing"
                           : " names no pin of the board: " + label);
    return false;
  }
  auto port = hw.gpioPort(boardPin->port);
  if (!port || !port->base || !port->enableRegister) {
    error = hw.name() + ": " + context + " is on port " + boardPin->port +
            ", which needs a base address and a clockGate";
    return false;
  }
  pin.portBase = *port->base;
  pin.bit = boardPin->bit;
  pin.enableRegister = *port->enableRegister;
  pin.enableBit = port->enableBit;
  return true;
}

// Compute stm32.i2c.v1 (F1/F2/F4) CR2.FREQ, CCR, TRISE at compile time.
bool computeStm32I2cV1Timing(int64_t clockHz, int64_t speedHz,
                             Stm32I2cBus &bus, std::string &error) {
  const int64_t freqMhz = clockHz / 1000000;
  if (freqMhz < 2 || freqMhz > 50) {
    error = bus.name + " (" + bus.peripheral + "): stm32.i2c.v1 requires " +
            bus.clock + " in 2..50 MHz (got " + hz(clockHz) + ")";
    return false;
  }
  if (speedHz <= 0 || speedHz > 400000) {
    error = bus.name + " (" + bus.peripheral +
            "): stm32.i2c.v1 supports speeds up to 400 kHz (got " +
            hz(speedHz) + ")";
    return false;
  }
  bus.v1FreqMhz = static_cast<uint32_t>(freqMhz);
  if (speedHz <= 100000) {
    // Standard mode: T_high = T_low = CCR * T_pclk1, min CCR = 4.
    int64_t ccr = (clockHz + speedHz) / (2 * speedHz);
    if (ccr < 4) {
      ccr = 4;
    }
    if (ccr > 0xFFF) {
      error = bus.name + " (" + bus.peripheral + "): cannot reach " +
              hz(speedHz) + " from " + bus.clock + " " + hz(clockHz);
      return false;
    }
    bus.v1Ccr = static_cast<uint32_t>(ccr);
    bus.v1Trise = static_cast<uint32_t>(std::min<int64_t>(63, freqMhz + 1));
  } else {
    // Fast mode (DUTY=0, T_low/T_high = 2): min PCLK1 = 4 MHz.
    if (freqMhz < 4) {
      error = bus.name + " (" + bus.peripheral +
              "): stm32.i2c.v1 Fast-mode requires " + bus.clock +
              " >= 4 MHz (got " + hz(clockHz) + ")";
      return false;
    }
    int64_t ccr = (clockHz + (3 * speedHz) / 2) / (3 * speedHz);
    if (ccr < 1) {
      ccr = 1;
    }
    if (ccr > 0xFFF) {
      error = bus.name + " (" + bus.peripheral + "): cannot reach " +
              hz(speedHz) + " from " + bus.clock + " " + hz(clockHz);
      return false;
    }
    bus.v1Ccr = 0x8000u | static_cast<uint32_t>(ccr);
    bus.v1Trise = static_cast<uint32_t>(
        std::min<int64_t>(63, (freqMhz * 300) / 1000 + 1));
  }
  return true;
}

// Compute stm32.i2c.v2 (F0/F3/F7/G0/L4/H7) I2C_TIMINGR at compile time.
bool computeStm32I2cV2Timing(int64_t clockHz, int64_t speedHz,
                             Stm32I2cBus &bus, std::string &error) {
  if (clockHz <= 0 || speedHz <= 0 || speedHz > 1000000) {
    error = bus.name + " (" + bus.peripheral +
            "): stm32.i2c.v2 supports speeds up to 1 MHz (got " + hz(speedHz) +
            ")";
    return false;
  }

  // I2C specification minimums (nanoseconds).
  double tLowMinNs = 4700.0;
  double tHighMinNs = 4000.0;
  double tSuDatNs = 250.0;
  double tRiseFallEstNs = 150.0;
  double lowRatio = 0.53;
  if (speedHz > 400000) {
    tLowMinNs = 500.0;
    tHighMinNs = 260.0;
    tSuDatNs = 50.0;
    tRiseFallEstNs = 60.0;
    lowRatio = 0.64;
  } else if (speedHz > 100000) {
    tLowMinNs = 1300.0;
    tHighMinNs = 600.0;
    tSuDatNs = 100.0;
    tRiseFallEstNs = 100.0;
    lowRatio = 0.64;
  }

  const double tClkNs = 1e9 / static_cast<double>(clockHz);
  const double targetPeriodNs = 1e9 / static_cast<double>(speedHz);
  // Analog filter (~50 ns) + 2..3 sync cycles overhead per SCL period.
  const double syncOverheadNs = 2.0 * (50.0 + 2.5 * tClkNs) + tRiseFallEstNs;

  bool found = false;
  double bestRelErr = 1e9;
  uint32_t bestTimingr = 0;

  for (int presc = 0; presc <= 15; ++presc) {
    const double tPrescNs = static_cast<double>(presc + 1) * tClkNs;
    const double availNs = targetPeriodNs - syncOverheadNs;
    if (availNs <= 2.0 * tPrescNs) {
      continue;
    }
    int scll = static_cast<int>(std::round((availNs * lowRatio) / tPrescNs)) - 1;
    int sclh =
        static_cast<int>(std::round((availNs * (1.0 - lowRatio)) / tPrescNs)) -
        1;
    const int minScll =
        std::max(0, static_cast<int>(std::ceil(tLowMinNs / tPrescNs)) - 1);
    const int minSclh =
        std::max(0, static_cast<int>(std::ceil(tHighMinNs / tPrescNs)) - 1);
    if (scll < minScll) {
      scll = minScll;
    }
    if (sclh < minSclh) {
      sclh = minSclh;
    }
    if (scll > 255 || sclh > 255) {
      continue;
    }
    int scldel =
        std::max(1, static_cast<int>(std::ceil((tSuDatNs + 100.0) / tPrescNs)) -
                        1);
    if (scldel > 15) {
      continue;
    }
    int sdadel = std::clamp(
        static_cast<int>(std::round(tSuDatNs / (2.0 * tPrescNs))), 1, 15);

    const double actualPeriodNs =
        syncOverheadNs + static_cast<double>(scll + sclh + 2) * tPrescNs;
    const double actualSpeed = 1e9 / actualPeriodNs;
    const double relErr =
        std::abs(actualSpeed - static_cast<double>(speedHz)) /
        static_cast<double>(speedHz);
    if (!found || relErr < bestRelErr) {
      found = true;
      bestRelErr = relErr;
      bestTimingr = (static_cast<uint32_t>(presc) << 28) |
                    (static_cast<uint32_t>(scldel) << 20) |
                    (static_cast<uint32_t>(sdadel) << 16) |
                    (static_cast<uint32_t>(sclh) << 8) |
                    static_cast<uint32_t>(scll);
    }
  }

  if (!found || bestRelErr > 0.15) {
    error = bus.name + " (" + bus.peripheral + "): cannot compute stm32.i2c.v2 "
            "TIMINGR for " +
            hz(speedHz) + " from " + bus.clock + " " + hz(clockHz);
    return false;
  }
  bus.v2Timingr = bestTimingr;
  return true;
}

bool resolveI2cBuses(const ResolvedHardware &hw, const Stm32Clocks &clock,
                     std::vector<Stm32I2cBus> &buses,
                     const std::set<std::string> *activeI2cPorts,
                     std::vector<std::string> &warnings, std::string &error) {
  buses.clear();
  for (const auto &port : hw.i2cPorts()) {
    Stm32I2cBus bus;
    bus.name = port.name;
    bus.active = !activeI2cPorts || activeI2cPorts->count(port.name) > 0;
    if (!bus.active) {
      // Keep slot in table so busId indices stay aligned with hw.i2cPorts().
      buses.push_back(std::move(bus));
      continue;
    }
    if (port.software) {
      error = hw.name() + ": i2cPort '" + port.name +
              "' uses I2c::Software, which is not implemented in the STM32 "
              "runtime yet";
      return false;
    }
    bus.peripheral = port.controller;
    auto periph = hw.peripheral(port.controller);
    if (!periph || periph->kind != "i2c" || !periph->base ||
        !periph->enableRegister) {
      error = hw.name() + ": i2cPort '" + port.name + "' controller '" +
              port.controller +
              "' must be an i2c peripheral with @ base and clockGate";
      return false;
    }
    if (periph->ip == "stm32.i2c.v1") {
      bus.ipVersion = 1;
    } else if (periph->ip == "stm32.i2c.v2") {
      bus.ipVersion = 2;
    } else {
      error = hw.name() + ": STM32 runtime has no I2C driver for " +
              periph->name + "'s ip \"" + periph->ip +
              "\" (supports stm32.i2c.v1 and stm32.i2c.v2)";
      return false;
    }
    const PeripheralClock pclk = peripheralClock(hw, clock.tree, periph->name);
    if (!pclk.ok) {
      error = pclk.error;
      return false;
    }
    warnings.insert(warnings.end(), pclk.warnings.begin(), pclk.warnings.end());
    bus.clock = pclk.node;
    bus.clockHz = pclk.hz;
    bus.speedHz = port.speedHz;
    bus.base = *periph->base;
    bus.enableRegister = *periph->enableRegister;
    bus.enableBit = periph->enableBit;
    bus.timeoutMs = static_cast<uint32_t>(port.timeoutMs);
    bus.internalPullUp = (port.pullUps == "InternalPullUp");
    bus.sdaAf = port.sdaSelect.value_or(4);
    bus.sclAf = port.sclSelect.value_or(4);

    if (bus.ipVersion == 1) {
      if (!computeStm32I2cV1Timing(bus.clockHz, bus.speedHz, bus, error)) {
        return false;
      }
    } else {
      if (!computeStm32I2cV2Timing(bus.clockHz, bus.speedHz, bus, error)) {
        return false;
      }
    }

    if (!resolveNamedPin(hw, "i2cPort '" + port.name + "' sda", port.sda,
                         bus.sda, error) ||
        !resolveNamedPin(hw, "i2cPort '" + port.name + "' scl", port.scl,
                         bus.scl, error)) {
      return false;
    }
    buses.push_back(std::move(bus));
  }
  return true;
}

} // namespace

bool resolveStm32Board(const ResolvedHardware &hw, Stm32Board &out,
                       std::string &error,
                       const std::set<std::string> *activeI2cPorts) {
  out = {};
  out.cpu = hw.stringProperty("cpu");
  out.fpu = hw.stringProperty("fpu");
  out.flashBytes = hw.recordInt("memory", "flash").value_or(0);
  out.ramBytes = hw.recordInt("memory", "ram").value_or(0);
  if (out.cpu.empty()) {
    error = hw.name() + " has no cpu (e.g. cpu: \"cortex-m4\")";
    return false;
  }
  if (out.flashBytes <= 0 || out.ramBytes <= 0) {
    error = hw.name() + " needs memory: { flash: <bytes> ram: <bytes> }";
    return false;
  }
  if (!resolveClock(hw, out.clock, error) ||
      !resolveConsole(hw, out.clock, out.console, out.warnings, error) ||
      !resolveI2cBuses(hw, out.clock, out.i2cBuses, activeI2cPorts,
                       out.warnings, error)) {
    return false;
  }
  // One warning per crystal, however many clocks come through it; the core
  // clock's (clock.tree.warnings) are reported with the core clock.
  const auto &core = out.clock.tree.warnings;
  std::vector<std::string> unique;
  for (const auto &w : out.warnings) {
    if (std::find(core.begin(), core.end(), w) == core.end() &&
        std::find(unique.begin(), unique.end(), w) == unique.end()) {
      unique.push_back(w);
    }
  }
  out.warnings = std::move(unique);
  return true;
}

std::string stm32BoardHeader(const ResolvedHardware &hw,
                             const Stm32Board &board) {
  std::ostringstream h;
  auto hex = [](uint64_t v) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%08llXUL", (unsigned long long)v);
    return std::string(text);
  };
  const auto &c = board.clock;
  h << "/* Generated by stride build for " << hw.name()
    << " from its Stride hardware data. Do not edit. */\n"
    << "#ifndef STRIDE_BOARD_H\n#define STRIDE_BOARD_H\n\n"
    << "/* Clocks, from the device's clockTree:";
  for (const auto &node : c.tree.nodes) {
    if (node.hz) {
      h << "\n *   " << node.name << " " << hz(*node.hz)
        << (node.exact ? "" : " (rounded)");
    }
  }
  h << "\n */\n"
    << "#define STRIDE_CORE_CLOCK_HZ " << c.coreHz << "UL\n\n"
    << "/* How the clocks start, from the device's clockSequence, in order:\n"
    << " * STRIDE_CLOCK_MODIFY(address, clear, set) and\n"
    << " * STRIDE_CLOCK_WAIT(address, mask, value). */\n"
    << "#define STRIDE_CLOCK_STEPS";
  for (const auto &op : c.start.operations) {
    h << " \\\n  "
      << (op.kind == ClockOperation::Kind::Modify ? "STRIDE_CLOCK_MODIFY("
                                                  : "STRIDE_CLOCK_WAIT(")
      << hex(uint64_t(op.address)) << ", " << hex(op.mask) << ", "
      << hex(op.value) << ")";
    if (!op.reason.empty()) {
      h << " /* " << op.reason << " */";
    }
  }
  h << "\n\n";

  const auto &k = board.console;
  h << "/* Console */\n"
    << "#define STRIDE_CONSOLE " << (k.present ? 1 : 0) << "\n";
  if (k.present) {
    h << "/* " << k.peripheral << " on " << k.tx.label << " (tx) and "
      << k.rx.label << " (rx), clocked by " << k.clock << " */\n"
      << "#define STRIDE_CONSOLE_BASE " << hex(uint64_t(k.base)) << "\n"
      << "#define STRIDE_CONSOLE_USART_V1 " << (k.usartV1 ? 1 : 0) << "\n"
      << "#define STRIDE_CONSOLE_CLOCK_HZ " << k.clockHz << "UL\n"
      << "#define STRIDE_CONSOLE_BAUD " << k.baud << "UL\n"
      << "#define STRIDE_CONSOLE_ENABLE_REG " << hex(uint64_t(k.enableRegister))
      << "\n"
      << "#define STRIDE_CONSOLE_ENABLE_BIT " << k.enableBit << "\n"
      << "#define STRIDE_CONSOLE_AF " << k.alternateFunction << "\n";
    for (const auto *pin : {&k.tx, &k.rx}) {
      const char *p = pin == &k.tx ? "TX" : "RX";
      h << "#define STRIDE_CONSOLE_" << p << "_PORT "
        << hex(uint64_t(pin->portBase)) << "\n"
        << "#define STRIDE_CONSOLE_" << p << "_PIN " << pin->bit << "\n"
        << "#define STRIDE_CONSOLE_" << p << "_ENABLE_REG "
        << hex(uint64_t(pin->enableRegister)) << "\n"
        << "#define STRIDE_CONSOLE_" << p << "_ENABLE_BIT " << pin->enableBit
        << "\n";
    }
  }

  h << "\n/* I2C buses */\n"
    << "#define STRIDE_I2C_COUNT " << board.i2cBuses.size() << "\n";
  if (!board.i2cBuses.empty()) {
    h << "#define STRIDE_I2C_BUSES_INIT { \\\n";
    for (size_t i = 0; i < board.i2cBuses.size(); ++i) {
      const auto &b = board.i2cBuses[i];
      h << "  /* [" << i << "] " << b.name;
      if (b.active) {
        h << ": " << b.peripheral << " (" << hz(b.speedHz) << " from "
          << b.clock << " " << hz(b.clockHz) << ")";
      } else {
        h << " (inactive)";
      }
      h << " */ \\\n";
      h << "  { " << (b.active ? 1 : 0) << ", " << b.ipVersion << ", "
        << hex(uint64_t(b.base)) << ", " << hex(uint64_t(b.enableRegister))
        << ", " << b.enableBit << ", " << b.v1FreqMhz << "UL, "
        << hex(b.v1Ccr) << ", " << b.v1Trise << "UL, " << hex(b.v2Timingr)
        << ", " << b.timeoutMs << "UL, " << (b.internalPullUp ? 1 : 0) << ", "
        << hex(uint64_t(b.sda.portBase)) << ", " << b.sda.bit << ", "
        << hex(uint64_t(b.sda.enableRegister)) << ", " << b.sda.enableBit
        << ", " << b.sdaAf << ", " << hex(uint64_t(b.scl.portBase)) << ", "
        << b.scl.bit << ", " << hex(uint64_t(b.scl.enableRegister)) << ", "
        << b.scl.enableBit << ", " << b.sclAf << " }";
      if (i + 1 < board.i2cBuses.size()) {
        h << ",";
      }
      h << " \\\n";
    }
    h << "}\n";
  }

  h << "\n#endif\n";
  return h.str();
}

} // namespace strd
