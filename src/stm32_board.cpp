#include "stridec/stm32_board.hpp"

#include "stride/stridegen/clocktree.hpp"
#include "stride/stridegen/hardwareresolver.hpp"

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
  clock.coreHz = *clock.tree.coreHz;
  // `clock` is what the program is told the core runs at; it must be the
  // clock the runtime really sets up.
  auto declared = hw.intProperty("clock");
  if (!declared || *declared != clock.coreHz) {
    error = hw.name() + ": clock is " +
            (declared ? hz(*declared) : std::string("missing")) +
            " but its clockTree makes " + clock.tree.coreClock + " " +
            hz(clock.coreHz) + "; set clock: " + std::to_string(clock.coreHz);
    return false;
  }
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
                    Stm32Console &console, std::string &error) {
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
  console.clock = usart->clock;
  const ClockNode *node = clock.tree.node(usart->clock);
  if (!node) {
    error = hw.name() + ": " + console.peripheral +
            " names no clock: its device must give the clockTree node that "
            "clocks it (clock: Pclk1)";
    return false;
  }
  if (!node->hz) {
    error = hw.name() + ": " + console.peripheral + "'s clock " + node->name +
            " has no clock: " + node->why;
    return false;
  }
  console.clockHz = *node->hz;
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
            std::to_string(console.baud) + " baud from " + node->name + " " +
            hz(console.clockHz);
    return false;
  }
  return resolvePin(hw, "tx", console.tx, error) &&
         resolvePin(hw, "rx", console.rx, error);
}

} // namespace

bool resolveStm32Board(const ResolvedHardware &hw, Stm32Board &out,
                       std::string &error) {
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
  return resolveClock(hw, out.clock, error) &&
         resolveConsole(hw, out.clock, out.console, error);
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
  h << "\n#endif\n";
  return h.str();
}

} // namespace strd
