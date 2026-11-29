#include "stridec/command_flasher.hpp"

#include "stride/parser/declarationnode.h"
#include "stride/utils/astquery.h"

#include <cctype>

namespace strd {

namespace {

std::string lower(std::string s) {
  for (char &c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

std::vector<std::string> argumentTemplates(const Flasher &flasher) {
  std::vector<std::string> result;
  auto list = flasher.declaration
                  ? flasher.declaration->getPropertyValue("arguments")
                  : nullptr;
  if (!list) {
    return result;
  }
  if (list->getNodeType() != AST::List) {
    result.push_back(ASTQuery::valueText(list));
    return result;
  }
  for (const auto &item : list->getChildren()) {
    result.push_back(ASTQuery::valueText(item));
  }
  return result;
}

// The text for one placeholder, or nullopt when nothing provides it.
std::optional<std::string> placeholderValue(const Flasher &flasher,
                                            const FlashInputs &inputs,
                                            const std::string &name,
                                            std::string &error) {
  auto file = [&](const std::filesystem::path &path)
      -> std::optional<std::string> {
    if (path.empty() || !std::filesystem::exists(path)) {
      error = "'" + flasher.name + "' needs {" + name +
              "}, but the build made no " +
              (path.empty() ? "." + name + " file" : path.string());
      return std::nullopt;
    }
    return path.string();
  };
  if (name == "elf") {
    return file(inputs.elf);
  }
  if (name == "hex") {
    return file(inputs.hex);
  }
  if (name == "bin") {
    return file(inputs.bin);
  }
  if (name == "uf2") {
    return file(inputs.uf2);
  }
  if (name == "port") {
    if (inputs.port.empty()) {
      error = "'" + flasher.name + "' needs {port}, but no serial port was found";
      return std::nullopt;
    }
    return inputs.port;
  }
  if (name == "cpu" && !inputs.cpu.empty()) {
    return inputs.cpu;
  }
  if (name == "board" && !inputs.board.empty()) {
    return inputs.board;
  }
  if (flasher.declaration) {
    if (auto value = ASTQuery::recordValue(
            flasher.declaration->getPropertyValue("values"), name)) {
      return ASTQuery::valueText(value);
    }
    if (auto value = flasher.declaration->getPropertyValue(name)) {
      return ASTQuery::valueText(value);
    }
  }
  error = "'" + flasher.name + "' uses {" + name +
          "}, but neither the build nor the entry's `values` gives it";
  return std::nullopt;
}

} // namespace

bool isCommandFlasher(const Flasher &flasher) {
  return flasher.kind == kCommandFlasherKind;
}

std::string commandFlasherRunner(const Flasher &flasher) {
  return lower(flasher.name);
}

std::optional<Flasher> findCommandFlasher(const ResolvedHardware &hw,
                                          const std::string &method) {
  const std::string wanted = lower(method);
  if (wanted.empty()) {
    return std::nullopt;
  }
  for (const auto &f : hw.flashers()) {
    if (isCommandFlasher(f) && (commandFlasherRunner(f) == wanted ||
                                lower(f.string("program")) == wanted)) {
      return f;
    }
  }
  return std::nullopt;
}

bool commandFlasherNeedsPort(const Flasher &flasher) {
  for (const auto &arg : argumentTemplates(flasher)) {
    if (arg.find("{port}") != std::string::npos) {
      return true;
    }
  }
  return false;
}

bool expandCommandFlasherArguments(const Flasher &flasher,
                                   const FlashInputs &inputs,
                                   std::vector<std::string> &args,
                                   std::string &error) {
  args.clear();
  for (const auto &templ : argumentTemplates(flasher)) {
    std::string arg;
    for (size_t i = 0; i < templ.size(); ++i) {
      const char c = templ[i];
      if ((c == '{' || c == '}') && i + 1 < templ.size() && templ[i + 1] == c) {
        arg += c;
        ++i;
        continue;
      }
      if (c != '{') {
        arg += c;
        continue;
      }
      const size_t close = templ.find('}', i + 1);
      if (close == std::string::npos) {
        error = "'" + flasher.name + "' has an unclosed '{' in argument '" +
                templ + "'";
        return false;
      }
      const std::string name = templ.substr(i + 1, close - i - 1);
      auto value = placeholderValue(flasher, inputs, name, error);
      if (!value) {
        return false;
      }
      arg += *value;
      i = close;
    }
    args.push_back(arg);
  }
  return true;
}

} // namespace strd
