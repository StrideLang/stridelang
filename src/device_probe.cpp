#include "stridec/device_probe.hpp"

#include "stride/stridegen/hardwareresolver.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <ostream>
#include <set>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#else
#include <sys/wait.h>
#endif

namespace strd {

namespace {

std::string toUpperStr(std::string s) {
  for (char &c : s) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return s;
}

std::string trimStr(const std::string &s) {
  size_t b = 0;
  while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) {
    ++b;
  }
  size_t e = s.size();
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) {
    --e;
  }
  return s.substr(b, e - b);
}

std::string extractVidPidFromHardwareId(const std::string &hwId) {
  std::string upper = toUpperStr(hwId);
  auto vidPos = upper.find("VID_");
  auto pidPos = upper.find("PID_");
  if (vidPos != std::string::npos && pidPos != std::string::npos &&
      vidPos + 8 <= upper.size() && pidPos + 8 <= upper.size()) {
    std::string vid = upper.substr(vidPos + 4, 4);
    std::string pid = upper.substr(pidPos + 4, 4);
    auto isHex4 = [](const std::string &h) {
      return h.size() == 4 &&
             std::all_of(h.begin(), h.end(), [](unsigned char c) {
               return std::isxdigit(c) != 0;
             });
    };
    if (isHex4(vid) && isHex4(pid)) {
      return vid + ":" + pid;
    }
  }
  return {};
}

std::string hexAddress(uint32_t address) {
  char text[16];
  std::snprintf(text, sizeof(text), "0x%08X", address);
  return text;
}

// What the device's debugId says, when it is complete.
std::optional<DebugId> debugIdOf(const ResolvedHardware &hw) {
  const auto address = hw.recordInt("debugId", "register");
  const auto mask = hw.recordInt("debugId", "mask");
  const auto value = hw.recordInt("debugId", "value");
  if (!address || !mask || !value) {
    return std::nullopt;
  }
  return DebugId{static_cast<uint32_t>(*address), static_cast<uint32_t>(*mask),
                 static_cast<uint32_t>(*value)};
}

bool flashesWith(const BoardCatalogEntry &entry, const std::string &flasher) {
  return std::find(entry.flashers.begin(), entry.flashers.end(), flasher) !=
         entry.flashers.end();
}

bool captureCommandOutput(const std::string &exe,
                          const std::vector<std::string> &args,
                          std::string &output, int &exitCode) {
  output.clear();
  exitCode = -1;

#ifdef _WIN32
  auto quoteWin = [](const std::string &arg) -> std::string {
    if (arg.empty()) {
      return "\"\"";
    }
    if (arg.find_first_of(" \t\"") == std::string::npos) {
      return arg;
    }
    std::string res = "\"";
    for (size_t i = 0; i < arg.size(); ++i) {
      size_t backslashes = 0;
      while (i < arg.size() && arg[i] == '\\') {
        ++backslashes;
        ++i;
      }
      if (i == arg.size()) {
        res.append(backslashes * 2, '\\');
        break;
      } else if (arg[i] == '"') {
        res.append(backslashes * 2 + 1, '\\');
        res.push_back('"');
      } else {
        res.append(backslashes, '\\');
        res.push_back(arg[i]);
      }
    }
    res.push_back('"');
    return res;
  };

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE readPipe = nullptr;
  HANDLE writePipe = nullptr;
  if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
    return false;
  }
  SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

  std::string cmdLine = quoteWin(exe);
  for (const auto &a : args) {
    cmdLine += " " + quoteWin(a);
  }

  STARTUPINFOA si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = writePipe;
  si.hStdError = writePipe;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION pi{};
  std::vector<char> mutableCmd(cmdLine.begin(), cmdLine.end());
  mutableCmd.push_back('\0');

  BOOL ok = CreateProcessA(exe.c_str(), mutableCmd.data(), nullptr, nullptr,
                           TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(writePipe);
  if (!ok) {
    CloseHandle(readPipe);
    return false;
  }

  char buf[4096];
  DWORD bytesRead = 0;
  while (ReadFile(readPipe, buf, sizeof(buf), &bytesRead, nullptr) &&
         bytesRead > 0) {
    output.append(buf, bytesRead);
  }
  CloseHandle(readPipe);

  WaitForSingleObject(pi.hProcess, 10000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  exitCode = static_cast<int>(code);
  return true;
#else
  std::string cmd = "\"" + exe + "\"";
  for (const auto &a : args) {
    cmd += " \"" + a + "\"";
  }
  cmd += " 2>&1";
  FILE *pipe = popen(cmd.c_str(), "r");
  if (!pipe) {
    return false;
  }
  char buf[4096];
  while (size_t n = std::fread(buf, 1, sizeof(buf), pipe)) {
    output.append(buf, n);
  }
  int status = pclose(pipe);
  if (WIFEXITED(status)) {
    exitCode = WEXITSTATUS(status);
  } else {
    exitCode = -1;
  }
  return true;
#endif
}

// The USB vendor of the ST-LINK, the debug probe asked with OpenOCD
constexpr const char *kStLinkVendor = "0483:";

bool isStLinkVidPid(const std::string &vidPid) {
  static constexpr const char *kStLinkIds[] = {
      "0483:3748", "0483:374B", "0483:374E",
      "0483:374F", "0483:3753", "0483:3754",
  };
  const std::string upper = toUpperStr(vidPid);
  for (const char *id : kStLinkIds) {
    if (upper == id) {
      return true;
    }
  }
  return false;
}

bool parseMdwAddressValue(const std::string &output, const std::string &addrHex,
                          uint32_t &outVal) {
  std::string needle = toUpperStr(addrHex) + ":";
  std::istringstream iss(output);
  std::string line;
  while (std::getline(iss, line)) {
    std::string upperLine = toUpperStr(line);
    auto pos = upperLine.find(needle);
    if (pos == std::string::npos) {
      continue;
    }
    std::string rest = trimStr(upperLine.substr(pos + needle.size()));
    std::istringstream valStream(rest);
    std::string tok;
    if (valStream >> tok) {
      try {
        size_t idx = 0;
        uint32_t parsed = static_cast<uint32_t>(std::stoul(tok, &idx, 16));
        if (idx > 0) {
          outVal = parsed;
          return true;
        }
      } catch (...) {
      }
    }
  }
  return false;
}

void mergeUniqueSorted(std::vector<std::string> &target,
                       const std::vector<std::string> &items) {
  std::set<std::string> seen(target.begin(), target.end());
  for (const auto &item : items) {
    if (!item.empty() && seen.insert(item).second) {
      target.push_back(item);
    }
  }
  std::sort(target.begin(), target.end());
}

} // namespace

std::vector<UsbDeviceInfo> enumeratePresentUsbDevices() {
  std::vector<UsbDeviceInfo> result;

#ifdef _WIN32
  HDEVINFO devInfo = SetupDiGetClassDevsA(
      nullptr, "USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
  if (devInfo == INVALID_HANDLE_VALUE) {
    return result;
  }

  // Deduplicate composite interfaces of the same physical VID:PID unless they
  // carry distinct COM ports.
  std::map<std::string, UsbDeviceInfo> byKey;
  SP_DEVINFO_DATA devData{};
  devData.cbSize = sizeof(devData);

  for (DWORD idx = 0; SetupDiEnumDeviceInfo(devInfo, idx, &devData); ++idx) {
    char hwIdBuf[1024]{};
    DWORD regType = 0;
    if (!SetupDiGetDeviceRegistryPropertyA(
            devInfo, &devData, SPDRP_HARDWAREID, &regType,
            reinterpret_cast<PBYTE>(hwIdBuf), sizeof(hwIdBuf) - 1, nullptr)) {
      continue;
    }

    std::string vidPid = extractVidPidFromHardwareId(hwIdBuf);
    if (vidPid.empty()) {
      continue;
    }

    std::string desc;
    char descBuf[512]{};
    if (SetupDiGetDeviceRegistryPropertyA(
            devInfo, &devData, SPDRP_FRIENDLYNAME, &regType,
            reinterpret_cast<PBYTE>(descBuf), sizeof(descBuf) - 1, nullptr) ||
        SetupDiGetDeviceRegistryPropertyA(
            devInfo, &devData, SPDRP_DEVICEDESC, &regType,
            reinterpret_cast<PBYTE>(descBuf), sizeof(descBuf) - 1, nullptr)) {
      desc = trimStr(descBuf);
    }

    std::string port;
    HKEY hDevKey = SetupDiOpenDevRegKey(devInfo, &devData, DICS_FLAG_GLOBAL, 0,
                                        DIREG_DEV, KEY_READ);
    if (hDevKey != INVALID_HANDLE_VALUE) {
      char portBuf[128]{};
      DWORD portLen = sizeof(portBuf);
      DWORD type = 0;
      if (RegQueryValueExA(hDevKey, "PortName", nullptr, &type,
                           reinterpret_cast<LPBYTE>(portBuf),
                           &portLen) == ERROR_SUCCESS &&
          type == REG_SZ) {
        port = trimStr(portBuf);
      }
      RegCloseKey(hDevKey);
    }

    const std::string key = vidPid + "|" + toUpperStr(port);
    auto it = byKey.find(key);
    if (it == byKey.end()) {
      UsbDeviceInfo info;
      info.vidPid = vidPid;
      info.port = port;
      info.description = desc;
      byKey.emplace(key, std::move(info));
    } else if (it->second.description.empty() && !desc.empty()) {
      it->second.description = desc;
    }
  }

  SetupDiDestroyDeviceInfoList(devInfo);

  // If a VID:PID has an entry with a COM port, drop the portless composite
  // parent/sibling entries for that same VID:PID so one board isn't listed
  // twice.
  std::set<std::string> vidPidsWithPort;
  for (const auto &[k, info] : byKey) {
    if (!info.port.empty()) {
      vidPidsWithPort.insert(info.vidPid);
    }
  }
  for (const auto &[k, info] : byKey) {
    if (info.port.empty() && vidPidsWithPort.count(info.vidPid)) {
      continue;
    }
    result.push_back(info);
  }
#elif defined(__linux__)
  std::error_code ec;
  const std::filesystem::path usbRoot("/sys/bus/usb/devices");
  if (std::filesystem::exists(usbRoot, ec)) {
    std::set<std::string> seenVidPid;
    for (const auto &entry : std::filesystem::directory_iterator(usbRoot, ec)) {
      std::ifstream vidIn(entry.path() / "idVendor");
      std::ifstream pidIn(entry.path() / "idProduct");
      if (!vidIn || !pidIn) {
        continue;
      }
      std::string vid, pid;
      std::getline(vidIn, vid);
      std::getline(pidIn, pid);
      vid = toUpperStr(trimStr(vid));
      pid = toUpperStr(trimStr(pid));
      if (vid.size() != 4 || pid.size() != 4) {
        continue;
      }
      std::string vidPid = vid + ":" + pid;
      if (!seenVidPid.insert(vidPid).second) {
        continue;
      }
      UsbDeviceInfo info;
      info.vidPid = vidPid;
      std::ifstream prodIn(entry.path() / "product");
      if (prodIn) {
        std::getline(prodIn, info.description);
        info.description = trimStr(info.description);
      }
      result.push_back(std::move(info));
    }
  }
#endif

  return result;
}

std::vector<BoardCatalogEntry> loadBoardCatalog(const std::string &strideRoot) {
  std::vector<BoardCatalogEntry> catalog;
  if (strideRoot.empty()) {
    return catalog;
  }

  std::error_code ec;
  const std::filesystem::path hwRoot =
      std::filesystem::path(strideRoot) / "hardware";
  if (!std::filesystem::exists(hwRoot, ec)) {
    return catalog;
  }

  HardwareResolver resolver(strideRoot);
  for (const auto &family : resolver.hardwareFamilies()) {
    const std::filesystem::path boardsDir = hwRoot / family / "boards";
    if (!std::filesystem::exists(boardsDir, ec) ||
        !std::filesystem::is_directory(boardsDir, ec)) {
      continue;
    }
    for (const auto &entry :
         std::filesystem::directory_iterator(boardsDir, ec)) {
      if (!entry.is_regular_file(ec) ||
          entry.path().extension() != ".stride") {
        continue;
      }
      const std::string boardName = entry.path().stem().string();
      auto hw = resolver.resolve("", boardName);
      if (!hw) {
        continue;
      }
      BoardCatalogEntry item;
      item.boardName = hw->name();
      item.deviceName = hw->layerName(HardwareKind::Device);
      item.platforms = resolver.platformsSupporting(*hw);
      item.meta = hw->stringProperty("meta");
      item.debugId = debugIdOf(*hw);
      for (const auto &flasher : hw->flashers()) {
        item.flashers.push_back(flasher.kind);
      }
      for (const auto &u : hw->nameListProperty("usb")) {
        item.usbIds.push_back(toUpperStr(u));
      }
      catalog.push_back(std::move(item));
    }
  }

  std::sort(catalog.begin(), catalog.end(),
            [](const BoardCatalogEntry &a, const BoardCatalogEntry &b) {
              return a.boardName < b.boardName;
            });
  return catalog;
}

std::vector<ProbedDevice>
matchConnectedDevices(const std::vector<SerialDeviceInfo> &serials,
                      const std::vector<UsbDeviceInfo> &usbDevices,
                      const std::vector<BoardCatalogEntry> &catalog) {
  std::vector<ProbedDevice> devices;
  std::set<std::string> coveredPorts;
  std::set<std::string> coveredVidPids;

  auto populateCatalogMatches = [&](ProbedDevice &dev) {
    if (dev.vidPid.empty()) {
      return;
    }
    const std::string upperVp = toUpperStr(dev.vidPid);
    std::set<std::string> matchedBoards;
    std::set<std::string> matchedPlatforms;
    std::string singleDevice;

    for (const auto &entry : catalog) {
      if (std::find(entry.usbIds.begin(), entry.usbIds.end(), upperVp) !=
          entry.usbIds.end()) {
        matchedBoards.insert(entry.boardName);
        for (const auto &p : entry.platforms) {
          matchedPlatforms.insert(p);
        }
        singleDevice = entry.deviceName;
      }
    }

    dev.boards.assign(matchedBoards.begin(), matchedBoards.end());
    dev.platforms.assign(matchedPlatforms.begin(), matchedPlatforms.end());
    if (!dev.boards.empty()) {
      dev.probeMethod = "usb";
      if (dev.boards.size() == 1) {
        dev.confirmed = true;
        dev.device = singleDevice;
      }
    }
  };

  // 1. Start from active serial ports, enriching with USB descriptions.
  for (const auto &ser : serials) {
    ProbedDevice dev;
    dev.kind = "serial";
    dev.port = ser.port;
    dev.vidPid = toUpperStr(ser.vidPid);

    for (const auto &u : usbDevices) {
      if ((!ser.port.empty() && toUpperStr(u.port) == toUpperStr(ser.port)) ||
          (!dev.vidPid.empty() && toUpperStr(u.vidPid) == dev.vidPid)) {
        if (dev.vidPid.empty()) {
          dev.vidPid = toUpperStr(u.vidPid);
        }
        if (dev.description.empty()) {
          dev.description = u.description;
        }
        break;
      }
    }

    populateCatalogMatches(dev);
    if (!dev.port.empty()) {
      coveredPorts.insert(toUpperStr(dev.port));
    }
    if (!dev.vidPid.empty()) {
      coveredVidPids.insert(dev.vidPid);
    }
    devices.push_back(std::move(dev));
  }

  // 2. Add present USB devices that weren't already covered by a serial port
  //    (e.g., Pico in BOOTSEL mode or pure SWD probes like ST-LINK/V2).
  for (const auto &u : usbDevices) {
    const std::string upperVp = toUpperStr(u.vidPid);
    const std::string upperPort = toUpperStr(u.port);
    if (!upperPort.empty() && coveredPorts.count(upperPort)) {
      continue;
    }
    if (upperPort.empty() && !upperVp.empty() &&
        coveredVidPids.count(upperVp)) {
      continue;
    }

    ProbedDevice dev;
    dev.kind = u.port.empty() ? "usb" : "serial";
    dev.port = u.port;
    dev.vidPid = upperVp;
    dev.description = u.description;
    populateCatalogMatches(dev);

    // Only include non-serial USB devices if they match a known board or
    // debug probe so we don't spam `stride devices` with mice/keyboards/hubs.
    if (dev.port.empty() && dev.boards.empty() && !isStLinkVidPid(upperVp)) {
      continue;
    }
    if (!upperVp.empty()) {
      coveredVidPids.insert(upperVp);
    }
    devices.push_back(std::move(dev));
  }

  return devices;
}

void applyProbedDeviceMatch(std::vector<ProbedDevice> &devices,
                            const std::string &deviceName,
                            const std::string &probeMethod,
                            const std::vector<BoardCatalogEntry> &catalog,
                            const std::string &vidPidHint) {
  if (deviceName.empty()) {
    return;
  }

  std::vector<std::string> matchingBoards;
  std::vector<std::string> matchingPlatforms;
  std::optional<DebugId> debugId;
  for (const auto &entry : catalog) {
    if (entry.deviceName == deviceName && entry.debugId) {
      debugId = entry.debugId;
      break;
    }
  }
  for (const auto &entry : catalog) {
    // A debug probe can't tell apart chips that share their debugId
    if (entry.deviceName == deviceName ||
        (debugId && entry.debugId && *entry.debugId == *debugId)) {
      matchingBoards.push_back(entry.boardName);
      mergeUniqueSorted(matchingPlatforms, entry.platforms);
    }
  }
  std::sort(matchingBoards.begin(), matchingBoards.end());

  // Try to narrow an existing connected device entry.
  for (auto &dev : devices) {
    if (!vidPidHint.empty() &&
        toUpperStr(dev.vidPid).rfind(toUpperStr(vidPidHint), 0) != 0) {
      continue;
    }

    bool overlaps = false;
    std::vector<std::string> narrowed;
    for (const auto &b : dev.boards) {
      if (std::find(matchingBoards.begin(), matchingBoards.end(), b) !=
          matchingBoards.end()) {
        narrowed.push_back(b);
        overlaps = true;
      }
    }

    if (overlaps) {
      dev.boards = std::move(narrowed);
      dev.device = deviceName;
      dev.debugId = debugId;
      dev.platforms.clear();
      for (const auto &b : dev.boards) {
        for (const auto &entry : catalog) {
          if (entry.boardName == b) {
            mergeUniqueSorted(dev.platforms, entry.platforms);
          }
        }
      }
      dev.probeMethod = probeMethod;
      dev.confirmed = (dev.boards.size() == 1);
      return;
    }
  }

  // Otherwise append a new probed device (e.g. external SWD probe or BOOTSEL
  // device not seen by OS serial enumeration).
  ProbedDevice probed;
  probed.kind = "probe";
  probed.device = deviceName;
  probed.debugId = debugId;
  probed.boards = std::move(matchingBoards);
  probed.platforms = std::move(matchingPlatforms);
  probed.probeMethod = probeMethod;
  probed.confirmed = (probed.boards.size() == 1);
  devices.push_back(std::move(probed));
}

std::string
identifyDeviceByDebugId(const std::string &output,
                        const std::vector<BoardCatalogEntry> &catalog) {
  const BoardCatalogEntry *found = nullptr;
  for (const auto &entry : catalog) {
    if (!entry.debugId) {
      continue;
    }
    uint32_t held = 0;
    if (!parseMdwAddressValue(output, hexAddress(entry.debugId->address),
                              held) ||
        (held & entry.debugId->mask) != entry.debugId->value) {
      continue;
    }
    if (found && !(*found->debugId == *entry.debugId)) {
      return {};
    }
    if (!found) {
      found = &entry;
    }
  }
  return found ? found->deviceName : std::string();
}

std::string
identifyDeviceByName(const std::string &output, const std::string &flasher,
                     const std::vector<BoardCatalogEntry> &catalog) {
  const std::string upper = toUpperStr(output);
  std::string found;
  for (const auto &entry : catalog) {
    // The longest name: one can begin with another
    if (flashesWith(entry, flasher) &&
        entry.deviceName.size() > found.size() &&
        upper.find(toUpperStr(entry.deviceName)) != std::string::npos) {
      found = entry.deviceName;
    }
  }
  return found;
}

std::vector<ProbedDevice>
probeConnectedDevices(const ProbeOptions &opts, std::ostream *verboseOut) {
  const std::vector<SerialDeviceInfo> serials = enumerateSerialDevices();
  const std::vector<UsbDeviceInfo> usbDevices = enumeratePresentUsbDevices();
  const std::vector<BoardCatalogEntry> catalog =
      loadBoardCatalog(opts.strideRoot);

  std::vector<ProbedDevice> devices =
      matchConnectedDevices(serials, usbDevices, catalog);

  if (!opts.activeProbe) {
    return devices;
  }

  // 1. Ask picotool if a board it flashes may be connected (or if no USB
  //    devices were enumerated).
  const bool hasPicotoolBoard = std::any_of(
      devices.begin(), devices.end(), [&catalog](const ProbedDevice &d) {
        return std::any_of(
            catalog.begin(), catalog.end(), [&d](const BoardCatalogEntry &e) {
              return flashesWith(e, "picotool") &&
                     std::find(d.boards.begin(), d.boards.end(),
                               e.boardName) != d.boards.end();
            });
      });
  if (hasPicotoolBoard || devices.empty()) {
    const std::string picotoolExe = findInstalledPicotool(opts.strideRoot);
    if (!picotoolExe.empty()) {
      std::string out;
      int rc = -1;
      if (opts.verbose && verboseOut) {
        *verboseOut << "  [probe] " << picotoolExe << " info\n";
      }
      if (captureCommandOutput(picotoolExe, {"info"}, out, rc) && rc == 0) {
        if (const std::string device =
                identifyDeviceByName(out, "picotool", catalog);
            !device.empty()) {
          applyProbedDeviceMatch(devices, device, "picotool", catalog);
        }
      }
    }
  }

  // 2. Read the identity registers the catalog's devices declare, via OpenOCD,
  //    if an ST-LINK is present and its board not yet confirmed.
  const bool hasUnconfirmedStLink = std::any_of(
      devices.begin(), devices.end(), [](const ProbedDevice &d) {
        return isStLinkVidPid(d.vidPid) && !d.confirmed;
      });
  std::set<uint32_t> idRegisters;
  for (const auto &entry : catalog) {
    if (entry.debugId) {
      idRegisters.insert(entry.debugId->address);
    }
  }
  if (hasUnconfirmedStLink && !idRegisters.empty()) {
    const std::string openocdExe = findInstalledOpenOcd(opts.strideRoot);
    if (!openocdExe.empty()) {
      std::string out;
      int rc = -1;
      std::vector<std::string> args;
      const std::filesystem::path openocdDir =
          std::filesystem::path(openocdExe).parent_path();
      if (std::filesystem::exists(openocdDir / "scripts")) {
        args.push_back("-s");
        args.push_back((openocdDir / "scripts").generic_string());
      } else if (std::filesystem::exists(openocdDir.parent_path() / "share" /
                                         "openocd" / "scripts")) {
        args.push_back("-s");
        args.push_back(
            (openocdDir.parent_path() / "share" / "openocd" / "scripts")
                .generic_string());
      }
      std::string readIds;
      for (uint32_t address : idRegisters) {
        readIds += "probe.cpu mdw " + hexAddress(address) + "; ";
      }
      args.insert(
          args.end(),
          {"-f", "interface/stlink.cfg",
           "-c",
           "transport select hla_swd; "
           "source [find target/swj-dp.tcl]; "
           "swj_newdap probe cpu -irlen 4; "
           "dap create probe.dap -chain-position probe.cpu; "
           "target create probe.cpu cortex_m -dap probe.dap; "
           "adapter speed 4000; "
           "init; " +
               readIds + "shutdown"});
      if (opts.verbose && verboseOut) {
        *verboseOut << "  [probe] " << openocdExe
                    << " -f interface/stlink.cfg (SWD identity registers)\n";
      }
      if (captureCommandOutput(openocdExe, args, out, rc) && rc == 0) {
        if (const std::string device = identifyDeviceByDebugId(out, catalog);
            !device.empty()) {
          applyProbedDeviceMatch(devices, device, "openocd", catalog,
                                 kStLinkVendor);
        }
      }
    }
  }

  return devices;
}

std::string
probeDeviceWithPicotool(const std::string &picotoolExe,
                        const std::vector<BoardCatalogEntry> &catalog,
                        bool *responded) {
  if (responded) {
    *responded = false;
  }
  if (picotoolExe.empty()) {
    return {};
  }
  std::string out;
  int rc = -1;
  if (!captureCommandOutput(picotoolExe, {"info"}, out, rc) || rc != 0) {
    return {};
  }
  if (responded) {
    *responded = true;
  }
  return identifyDeviceByName(out, "picotool", catalog);
}

namespace {

// Whether the connected device can be the target's: by name or, as chips can
// share the identity a debug probe reads, by that.
bool devicesAreCompatible(const ProbedDevice &detected,
                          const TargetBoardIdentity &target) {
  return toUpperStr(detected.device) == toUpperStr(target.deviceName) ||
         (detected.debugId && target.debugId &&
          *detected.debugId == *target.debugId);
}

bool listContainsCaseInsensitive(const std::vector<std::string> &items,
                                 const std::string &needle) {
  const std::string upperNeedle = toUpperStr(needle);
  for (const auto &item : items) {
    if (toUpperStr(item) == upperNeedle) {
      return true;
    }
  }
  return false;
}

bool deviceIsIdentifiable(const ProbedDevice &dev) {
  return !dev.boards.empty() || !dev.device.empty();
}

bool deviceMatchesTarget(const ProbedDevice &dev,
                         const TargetBoardIdentity &target) {
  if (!dev.device.empty() && !target.deviceName.empty()) {
    return devicesAreCompatible(dev, target);
  }
  if (!dev.boards.empty()) {
    for (const auto &board : dev.boards) {
      if (toUpperStr(board) == toUpperStr(target.boardName) ||
          listContainsCaseInsensitive(target.layers, board)) {
        return true;
      }
    }
    if (!dev.vidPid.empty() &&
        listContainsCaseInsensitive(target.usbIds, dev.vidPid)) {
      return true;
    }
    return false;
  }
  if (!dev.vidPid.empty() &&
      listContainsCaseInsensitive(target.usbIds, dev.vidPid)) {
    return true;
  }
  return false;
}

std::string describeTarget(const TargetBoardIdentity &target) {
  std::string out = target.boardName.empty() ? "unknown board" : target.boardName;
  if (!target.deviceName.empty() &&
      toUpperStr(target.deviceName) != toUpperStr(target.boardName)) {
    out += " (" + target.deviceName + ")";
  }
  return out;
}

std::string describeProbedDevice(const ProbedDevice &dev) {
  std::ostringstream ss;
  if (dev.confirmed && !dev.boards.empty()) {
    ss << dev.boards.front();
    if (!dev.device.empty()) {
      ss << " (" << dev.device << ")";
    }
  } else if (!dev.boards.empty()) {
    for (size_t i = 0; i < dev.boards.size(); ++i) {
      if (i > 0) {
        ss << "/";
      }
      ss << dev.boards[i];
    }
    if (!dev.device.empty()) {
      ss << " (" << dev.device << ")";
    }
  } else if (!dev.device.empty()) {
    ss << dev.device;
  } else {
    ss << "unknown device";
  }
  if (!dev.port.empty()) {
    ss << " on " << dev.port;
  } else if (!dev.vidPid.empty()) {
    ss << " [USB " << dev.vidPid << "]";
  }
  if (!dev.probeMethod.empty()) {
    ss << " [via " << dev.probeMethod << "]";
  }
  return ss.str();
}

} // namespace

TargetBoardIdentity targetIdentityFromHardware(const ResolvedHardware &hw) {
  TargetBoardIdentity id;
  id.boardName = hw.name();
  id.deviceName = hw.layerName(HardwareKind::Device);
  id.debugId = debugIdOf(hw);
  for (const auto &layer : hw.chain()) {
    if (!layer.name.empty()) {
      id.layers.push_back(layer.name);
    }
  }
  for (const auto &u : hw.nameListProperty("usb")) {
    id.usbIds.push_back(toUpperStr(u));
  }
  return id;
}

BoardCheckResult checkConnectedBoard(const TargetBoardIdentity &target,
                                     const std::vector<ProbedDevice> &connected,
                                     const std::string &requestedPort) {
  BoardCheckResult res;

  if (!requestedPort.empty()) {
    const std::string upperPort = toUpperStr(requestedPort);
    for (const auto &dev : connected) {
      if (toUpperStr(dev.port) != upperPort) {
        continue;
      }
      if (deviceMatchesTarget(dev, target)) {
        res.status = BoardCheckStatus::Matched;
        res.matchedDevice = dev;
        res.message = describeProbedDevice(dev);
        return res;
      }
      if (deviceIsIdentifiable(dev)) {
        res.status = BoardCheckStatus::Mismatch;
        res.message = "connected board mismatch on " + dev.port +
                      ": expected " + describeTarget(target) +
                      ", but detected " + describeProbedDevice(dev);
        return res;
      }
      res.status = BoardCheckStatus::Inconclusive;
      res.message = "device on " + dev.port + " could not be identified";
      return res;
    }
    res.status = BoardCheckStatus::Inconclusive;
    res.message = "requested port " + requestedPort + " was not identified";
    return res;
  }

  // No specific port requested: check if any connected device matches target.
  std::optional<ProbedDevice> bestMatch;
  for (const auto &dev : connected) {
    if (!deviceMatchesTarget(dev, target)) {
      continue;
    }
    if (!bestMatch || (dev.confirmed && !bestMatch->confirmed)) {
      bestMatch = dev;
    }
  }
  if (bestMatch) {
    res.status = BoardCheckStatus::Matched;
    res.matchedDevice = *bestMatch;
    res.message = describeProbedDevice(*bestMatch);
    return res;
  }

  // No matching device found: report a mismatch if identifiable non-matching
  // board(s) are connected.
  std::vector<std::string> detectedDescriptions;
  for (const auto &dev : connected) {
    if (deviceIsIdentifiable(dev)) {
      detectedDescriptions.push_back(describeProbedDevice(dev));
    }
  }
  if (!detectedDescriptions.empty()) {
    std::ostringstream msg;
    msg << "connected board mismatch: expected " << describeTarget(target)
        << ", but detected ";
    for (size_t i = 0; i < detectedDescriptions.size(); ++i) {
      if (i > 0) {
        msg << "; ";
      }
      msg << detectedDescriptions[i];
    }
    res.status = BoardCheckStatus::Mismatch;
    res.message = msg.str();
    return res;
  }

  res.status = BoardCheckStatus::Inconclusive;
  res.message = "no identifiable board detected";
  return res;
}

bool verifyConnectedBoardForFlash(const ResolvedHardware &hw,
                                  const BoardBuildOptions &opts,
                                  const std::string &strideRoot,
                                  std::ostream &out, std::ostream &err) {
  if (opts.noBoardCheck) {
    return true;
  }

  ProbeOptions probeOpts;
  probeOpts.strideRoot = strideRoot;
  probeOpts.activeProbe = true;
  probeOpts.verbose = opts.verbose;

  const std::vector<ProbedDevice> connected =
      probeConnectedDevices(probeOpts, opts.verbose ? &out : nullptr);
  const BoardCheckResult result = checkConnectedBoard(
      targetIdentityFromHardware(hw), connected, opts.serialPort);

  if (result.status == BoardCheckStatus::Mismatch) {
    err << "stride: error: " << result.message << "\n"
        << "hint: connect " << hw.name()
        << ", pass --boardOverride=<Board>, or pass --no-board-check to "
           "bypass this check.\n";
    return false;
  }
  if (opts.verbose) {
    if (result.status == BoardCheckStatus::Matched) {
      out << "Verified connected board: " << result.message << "\n";
    } else {
      out << "Board check inconclusive (" << result.message
          << "); proceeding with flash.\n";
    }
  }
  return true;
}

} // namespace strd
