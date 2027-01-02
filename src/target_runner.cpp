#include "stridec/board_builder.hpp"
#include "stridec/command_flasher.hpp"
#include "stridec/device_probe.hpp"

#include "stride/parser/ast.h"
#include "stride/utils/featureresolver.h"
#include "stride/stridegen/clocktree.hpp"
#include "stride/stridegen/hardwareresolver.hpp"
#include "stride/stridegen/toolmanager.hpp"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/utils/astfunctions.h"
#include "stride/utils/astquery.h"

#include <algorithm>
#include "stride/stridejit/strideruntime_string.h"
#include "stridec/desktop_project.hpp"
#include <atomic>
#include <chrono>
#include <thread>
#include <csignal>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef _WIN32
#include <fcntl.h>
#include <termios.h>
#endif
#endif

namespace {

std::atomic<bool> g_stopSerialMonitor{false};

#ifdef _WIN32
BOOL WINAPI consoleMonitorCtrlHandler(DWORD ctrlType) {
  if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT) {
    g_stopSerialMonitor.store(true);
    return TRUE;
  }
  return FALSE;
}
#else
void posixMonitorSigIntHandler(int) { g_stopSerialMonitor.store(true); }
#endif

bool streamSerialMonitor(const std::string &port, int baud, std::ostream &out,
                         std::ostream &err) {
  g_stopSerialMonitor.store(false);
#ifdef _WIN32
  SetConsoleCtrlHandler(consoleMonitorCtrlHandler, TRUE);
  std::string devPath = port;
  if (devPath.rfind("\\\\.\\", 0) != 0) {
    devPath = "\\\\.\\" + devPath;
  }
  HANDLE hSerial = INVALID_HANDLE_VALUE;
  for (int attempt = 0; attempt < 15 && !g_stopSerialMonitor.load(); ++attempt) {
    hSerial = CreateFileA(devPath.c_str(), GENERIC_READ, 0, nullptr,
                          OPEN_EXISTING, 0, nullptr);
    if (hSerial != INVALID_HANDLE_VALUE) {
      break;
    }
    Sleep(200);
  }
  if (hSerial == INVALID_HANDLE_VALUE) {
    SetConsoleCtrlHandler(consoleMonitorCtrlHandler, FALSE);
    err << "stride: error: could not open serial port '" << port << "'\n";
    return false;
  }

  DCB dcb{};
  dcb.DCBlength = sizeof(dcb);
  if (GetCommState(hSerial, &dcb)) {
    dcb.BaudRate = static_cast<DWORD>(baud);
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    SetCommState(hSerial, &dcb);
  }
  COMMTIMEOUTS timeouts{};
  timeouts.ReadIntervalTimeout = 50;
  timeouts.ReadTotalTimeoutConstant = 100;
  timeouts.ReadTotalTimeoutMultiplier = 0;
  SetCommTimeouts(hSerial, &timeouts);

  char buf[512];
  while (!g_stopSerialMonitor.load()) {
    DWORD bytesRead = 0;
    if (!ReadFile(hSerial, buf, sizeof(buf), &bytesRead, nullptr)) {
      break;
    }
    if (bytesRead > 0) {
      out.write(buf, static_cast<std::streamsize>(bytesRead));
      out.flush();
    }
  }
  CloseHandle(hSerial);
  SetConsoleCtrlHandler(consoleMonitorCtrlHandler, FALSE);
  return true;
#else
  auto prevHandler = std::signal(SIGINT, posixMonitorSigIntHandler);
  int fd = -1;
  for (int attempt = 0; attempt < 15 && !g_stopSerialMonitor.load(); ++attempt) {
    fd = ::open(port.c_str(), O_RDONLY | O_NOCTTY);
    if (fd >= 0) {
      break;
    }
    ::usleep(200000);
  }
  if (fd < 0) {
    std::signal(SIGINT, prevHandler);
    err << "stride: error: could not open serial port '" << port << "'\n";
    return false;
  }
  struct termios tty{};
  if (::tcgetattr(fd, &tty) == 0) {
    ::cfmakeraw(&tty);
    speed_t spd = B115200;
    if (baud == 9600) spd = B9600;
    else if (baud == 19200) spd = B19200;
    else if (baud == 38400) spd = B38400;
    else if (baud == 57600) spd = B57600;
    ::cfsetispeed(&tty, spd);
    ::cfsetospeed(&tty, spd);
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 1;
    ::tcsetattr(fd, TCSANOW, &tty);
  }
  char buf[512];
  while (!g_stopSerialMonitor.load()) {
    ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n > 0) {
      out.write(buf, static_cast<std::streamsize>(n));
      out.flush();
    } else if (n < 0) {
      break;
    }
  }
  ::close(fd);
  std::signal(SIGINT, prevHandler);
  return true;
#endif
}

} // namespace

namespace strd {

namespace {

std::string toLowerCopy(std::string s) {
  for (char &c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

std::string toUpperCopy(std::string s) {
  for (char &c : s) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return s;
}

std::string escapeJsonString(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
        out += buf;
      } else {
        out.push_back(static_cast<char>(c));
      }
      break;
    }
  }
  return out;
}

std::string findExeInDir(const std::filesystem::path &dir,
                         const std::string &name) {
  std::error_code ec;
  if (!std::filesystem::exists(dir, ec) ||
      !std::filesystem::is_directory(dir, ec)) {
    return {};
  }
#ifdef _WIN32
  for (const std::string &cand : {name + ".exe", name + ".cmd", name}) {
#else
  for (const std::string &cand : {name}) {
#endif
    std::filesystem::path p = dir / cand;
    if (std::filesystem::exists(p, ec) &&
        std::filesystem::is_regular_file(p, ec)) {
      return p.string();
    }
  }
  return {};
}

std::string findExeInPath(const std::string &name) {
  const char *pathEnv = std::getenv("PATH");
  if (!pathEnv) {
    return {};
  }
  std::string pathStr(pathEnv);
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  std::stringstream ss(pathStr);
  std::string dir;
  while (std::getline(ss, dir, sep)) {
    if (dir.empty()) {
      continue;
    }
    if (auto found = findExeInDir(dir, name); !found.empty()) {
      return found;
    }
  }
  return {};
}

std::string findRunnerTool(const std::string &exeName,
                           const std::string &toolManagerKey,
                           const std::string &strideRoot) {
  if (auto p = findExeInPath(exeName); !p.empty()) {
    return p;
  }
  if (!strideRoot.empty() && !toolManagerKey.empty()) {
    ToolManager tm(strideRoot);
    auto it = tm.localTools.find(toolManagerKey);
    if (it != tm.localTools.end() && !it->second.empty()) {
      std::filesystem::path p(it->second);
      if (std::filesystem::exists(p)) {
        return p.string();
      }
      if (auto sibling = findExeInDir(p.parent_path(), exeName);
          !sibling.empty()) {
        return sibling;
      }
    }
  }
  return {};
}

int runRunnerSubprocess(const std::string &exe,
                        const std::vector<std::string> &args, bool verbose,
                        std::ostream &out) {
  if (verbose) {
    out << "  -> " << exe;
    for (const auto &a : args) {
      out << " " << a;
    }
    out << "\n";
  }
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

  std::string cmdLine = quoteWin(exe);
  for (const auto &a : args) {
    cmdLine += " " + quoteWin(a);
  }
  STARTUPINFOA si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<char> mutableCmd(cmdLine.begin(), cmdLine.end());
  mutableCmd.push_back('\0');

  if (!CreateProcessA(exe.c_str(), mutableCmd.data(), nullptr, nullptr, TRUE,
                      0, nullptr, nullptr, &si, &pi)) {
    return -1;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exitCode = 1;
  GetExitCodeProcess(pi.hProcess, &exitCode);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return static_cast<int>(exitCode);
#else
  pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    std::vector<char *> cArgs;
    cArgs.reserve(args.size() + 2);
    cArgs.push_back(const_cast<char *>(exe.c_str()));
    for (const auto &a : args) {
      cArgs.push_back(const_cast<char *>(a.c_str()));
    }
    cArgs.push_back(nullptr);
    execvp(exe.c_str(), cArgs.data());
    _exit(127);
  }
  int status = 0;
  if (waitpid(pid, &status, 0) < 0) {
    return -1;
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

std::string defaultDesktopDebugAdapter() {
#if defined(_WIN32)
  return "cppvsdbg";
#elif defined(__APPLE__)
  return "lldb";
#else
  return "cppdbg";
#endif
}

void writeTargetManifestFile(const std::filesystem::path &manifestPath,
                             const TargetDescriptor &desc, bool verbose,
                             std::ostream &out, std::ostream &err) {
  std::error_code ec;
  if (manifestPath.has_parent_path()) {
    std::filesystem::create_directories(manifestPath.parent_path(), ec);
  }
  std::ofstream f(manifestPath, std::ios::binary);
  if (!f) {
    err << "stride: warning: could not write " << manifestPath.string() << "\n";
    return;
  }
  f << targetDescriptorToJson(desc);
  if (verbose) {
    out << "Target manifest: " << manifestPath.string() << "\n";
  }
}

void printUnifiedHelp(std::ostream &os, const std::string &mode) {
  if (mode == "run") {
    os << "Usage: stride run [options] <file.stride>\n\n"
       << "Build and run a Stride program (executes desktop/JIT targets or "
          "flashes & monitors board targets).\n\n";
  } else if (mode == "flash") {
    printBoardBuildHelp(os, true);
    return;
  } else {
    os << "Usage: stride build [options] <file.stride>\n\n"
       << "Build a Stride program (board firmware .hex/.elf or desktop/JIT "
          "object/manifest).\n\n";
  }
  os << "Options:\n"
     << "  -o <file>                Output artifact path\n"
     << "  --system=<name>          Override target platform/system (alias: --platformOverride)\n"
     << "  --boardOverride=<name>   Override target board from 'use <System> "
        "on <Board>'\n";
  if (mode == "run" || mode == "flash") {
    os << "  --port=<port>, -P <port> Serial port for board upload/monitor "
          "(auto-detected if omitted)\n"
       << "  --probe                  Flash using the board's debug probe "
          "(e.g. OpenOCD/SWD)\n"
       << "  --upload-method=<name>   Override board upload method "
          "(picotool, openocd, swd, probe-rs, auto, or a commandFlasher's "
          "name, ...)\n"
       << "  --probe-interface=<cfg>  Override OpenOCD probe interface config "
          "(implies --probe)\n"
       << "  --no-prompt              Do not prompt interactively for BOOTSEL "
          "or downloads\n"
       << "  --no-board-check         Skip checking that the connected board "
          "matches the target\n"
       << "  --no-monitor             Do not open the serial COM port after flashing ('stride run')\n"
       << "  --monitor                Open the serial COM port after flashing ('stride flash')\n"
       << "  --baud=<rate>            Override serial monitor baud rate (default: board baud)\n";
  }
  os << "  --project-dir=<dir>      Desktop: where to write the CMake project "
        "(default: <program>_desktop)\n"
     << "  --library                Desktop: build the program as a static "
        "library, without main()\n"
     << "  --no-project             Desktop: write only the object, header and "
        "manifest\n";
  os << "  --build-dir=<dir>        Directory for intermediate artifacts\n"
     << "  -O0, -O1, -O2, -O3, -Os, -Oz\n"
     << "                           Optimization level (default: 2)\n"
     << "  --strict                 Make a String write that can be cut off an "
        "error\n"
     << "  --no-validate            Skip the program checks run after resolving\n"
     << "  --no-bounds-check        Disable runtime array bounds checks and "
        "OOB status\n"
     << "  -I <dir>                 Add include search path\n"
     << "  -D <name>, --feature=<name>, --features=<list>\n"
     << "                           Enable feature(s) or variant(s)\n"
     << "  --no-feature=<name>      Disable feature or variant\n"
     << "  --no-default-features    Disable declared default features\n"
     << "  --strideroot=<dir>       Custom STRIDEROOT directory\n"
     << "  -v, --verbose            Verbose build and run output\n"
     << "  -h, --help               Show this help message\n";
}

bool parseUnifiedOptions(const std::vector<std::string> &args,
                         const std::string &strideRoot,
                         const std::string &mode, BoardBuildOptions &opts,
                         bool &showHelp, std::ostream &err) {
  opts.strideRoot = strideRoot;
  opts.upload = (mode == "flash" || mode == "run");
  showHelp = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &arg = args[i];
    bool missingValue = false;
    auto nextVal = [&](const std::string &flag, std::string &val) -> bool {
      if (arg == flag) {
        if (i + 1 < args.size()) {
          val = args[++i];
        } else {
          missingValue = true;
        }
        return true;
      }
      if (arg.rfind(flag + "=", 0) == 0) {
        val = arg.substr(flag.size() + 1);
        return true;
      }
      return false;
    };

    std::string port;
    std::string uploadMethodOverride;
    std::string probeInterfaceOverride;
    if (arg == "-h" || arg == "--help") {
      showHelp = true;
      return true;
    } else if (nextVal("-o", opts.outputFile)) {
    } else if (nextVal("--system", opts.systemOverride) ||
               nextVal("--platformOverride", opts.systemOverride)) {
    } else if (nextVal("--boardOverride", opts.boardOverride)) {
    } else if (nextVal("--port", port) || nextVal("-P", port)) {
      if (mode == "build") {
        err << "stride: error: '" << arg
            << "' only applies to uploading; use 'stride flash' or 'stride "
               "run'\n";
        return false;
      }
      opts.serialPort = port;
    } else if (arg == "--probe") {
      if (mode == "build") {
        err << "stride: error: '--probe' only applies to uploading; use 'stride "
               "flash' or 'stride run'\n";
        return false;
      }
      opts.useProbe = true;
    } else if (nextVal("--upload-method", uploadMethodOverride)) {
      if (mode == "build") {
        err << "stride: error: '" << arg
            << "' only applies to uploading; use 'stride flash' or 'stride "
               "run'\n";
        return false;
      }
      opts.uploadMethod = uploadMethodOverride;
    } else if (nextVal("--probe-interface", probeInterfaceOverride)) {
      if (mode == "build") {
        err << "stride: error: '" << arg
            << "' only applies to uploading; use 'stride flash' or 'stride "
               "run'\n";
        return false;
      }
      opts.probeInterface = probeInterfaceOverride;
      opts.useProbe = true;
    } else if (arg == "--no-prompt") {
      opts.noPrompt = true;
    } else if (arg == "--no-board-check") {
      if (mode == "build") {
        err << "stride: error: '--no-board-check' only applies to uploading; "
               "use 'stride flash' or 'stride run'\n";
        return false;
      }
      opts.noBoardCheck = true;
    } else if (arg == "--no-monitor") {
      opts.noMonitor = true;
    } else if (arg == "--monitor") {
      opts.monitor = true;
    } else if (std::string baudStr; nextVal("--baud", baudStr)) {
      try {
        opts.monitorBaud = std::stoi(baudStr);
      } catch (...) {
        err << "stride: error: invalid baud rate '" << baudStr << "'\n";
        return false;
      }
      if (opts.monitorBaud <= 0) {
        err << "stride: error: baud rate must be positive\n";
        return false;
      }
    } else if (nextVal("--project-dir", opts.projectDir)) {
    } else if (arg == "--library") {
      opts.library = true;
    } else if (arg == "--no-project") {
      opts.noProject = true;
    } else if (nextVal("--build-dir", opts.buildDir)) {
    } else if (nextVal("--strideroot", opts.strideRoot)) {
    } else if (arg == "--upload" || arg == "--flash") {
      err << "stride: error: unknown option '" << arg
          << "'; use 'stride flash' to build and upload\n";
      return false;
    } else if (arg == "--strict") {
      opts.strict = true;
    } else if (arg == "--no-validate") {
      opts.validate = false;
    } else if (arg == "--no-bounds-check") {
      opts.boundsCheck = false;
    } else if (arg == "--no-default-features") {
      opts.noDefaultFeatures = true;
    } else if (arg == "-v" || arg == "--verbose") {
      opts.verbose = true;
    } else if (arg == "-O0") {
      opts.optimizationLevel = 0;
    } else if (arg == "-O1") {
      opts.optimizationLevel = 1;
    } else if (arg == "-O2" || arg == "-Os" || arg == "-Oz") {
      opts.optimizationLevel = 2;
    } else if (arg == "-O3") {
      opts.optimizationLevel = 3;
    } else if (arg.rfind("-I", 0) == 0) {
      if (arg.size() > 2)
        opts.includeDirs.push_back(arg.substr(2));
      else if (i + 1 < args.size())
        opts.includeDirs.push_back(args[++i]);
      else
        missingValue = true;
    } else if (arg.rfind("-D", 0) == 0) {
      if (arg.size() > 2)
        opts.featureToggles.push_back(arg.substr(2));
      else if (i + 1 < args.size())
        opts.featureToggles.push_back(args[++i]);
      else
        missingValue = true;
    } else if (std::string feat; nextVal("--feature", feat)) {
      opts.featureToggles.push_back(feat);
    } else if (std::string feats; nextVal("--features", feats)) {
      std::stringstream ss(feats);
      std::string item;
      while (std::getline(ss, item, ',')) {
        if (!item.empty()) {
          opts.featureToggles.push_back(item);
        }
      }
    } else if (std::string noFeat; nextVal("--no-feature", noFeat)) {
      opts.disabledFeatures.push_back(noFeat);
    } else if (!arg.empty() && arg[0] == '-') {
      err << "stride: error: unknown option '" << arg << "' for 'stride "
          << mode << "'\n";
      return false;
    } else if (!opts.inputFile.empty()) {
      err << "stride: error: 'stride " << mode
          << "' takes one .stride file, got '" << opts.inputFile << "' and '"
          << arg << "'\n";
      return false;
    } else {
      opts.inputFile = arg;
    }

    if (missingValue) {
      err << "stride: error: '" << arg << "' requires a value\n";
      return false;
    }
  }
  return true;
}

} // namespace

std::vector<SerialDeviceInfo> enumerateSerialDevices() {
  std::vector<SerialDeviceInfo> devices;
#ifdef _WIN32
  std::map<std::string, std::string> activePorts;
  {
    HKEY hSerialComm = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0,
                      KEY_READ, &hSerialComm) == ERROR_SUCCESS) {
      DWORD index = 0;
      char valueName[256];
      BYTE data[256];
      while (true) {
        DWORD nameLen = sizeof(valueName);
        DWORD dataLen = sizeof(data);
        DWORD type = 0;
        LONG rc = RegEnumValueA(hSerialComm, index++, valueName, &nameLen,
                                nullptr, &type, data, &dataLen);
        if (rc != ERROR_SUCCESS) {
          break;
        }
        if (type == REG_SZ && dataLen > 0) {
          std::string port(reinterpret_cast<const char *>(data));
          activePorts[toUpperCopy(port)] = port;
        }
      }
      RegCloseKey(hSerialComm);
    }
  }

  if (activePorts.empty()) {
    return devices;
  }

  std::map<std::string, std::string> portToVidPid;
  HKEY hUsb = nullptr;
  if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                    "SYSTEM\\CurrentControlSet\\Enum\\USB", 0, KEY_READ,
                    &hUsb) == ERROR_SUCCESS) {
    DWORD devIdx = 0;
    char devKeyName[256];
    while (true) {
      DWORD devKeyLen = sizeof(devKeyName);
      if (RegEnumKeyExA(hUsb, devIdx++, devKeyName, &devKeyLen, nullptr, nullptr,
                        nullptr, nullptr) != ERROR_SUCCESS) {
        break;
      }
      std::string devUpper = toUpperCopy(std::string(devKeyName));
      std::string vidPid;
      auto vidPos = devUpper.find("VID_");
      auto pidPos = devUpper.find("PID_");
      if (vidPos != std::string::npos && pidPos != std::string::npos &&
          vidPos + 8 <= devUpper.size() && pidPos + 8 <= devUpper.size()) {
        vidPid = devUpper.substr(vidPos + 4, 4) + ":" +
                 devUpper.substr(pidPos + 4, 4);
      }

      HKEY hDev = nullptr;
      if (RegOpenKeyExA(hUsb, devKeyName, 0, KEY_READ, &hDev) != ERROR_SUCCESS) {
        continue;
      }
      DWORD instIdx = 0;
      char instKeyName[256];
      while (true) {
        DWORD instKeyLen = sizeof(instKeyName);
        if (RegEnumKeyExA(hDev, instIdx++, instKeyName, &instKeyLen, nullptr,
                          nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
          break;
        }
        HKEY hParams = nullptr;
        std::string paramSubkey =
            std::string(instKeyName) + "\\Device Parameters";
        if (RegOpenKeyExA(hDev, paramSubkey.c_str(), 0, KEY_READ, &hParams) ==
            ERROR_SUCCESS) {
          char portBuf[128];
          DWORD portLen = sizeof(portBuf);
          DWORD type = 0;
          if (RegQueryValueExA(hParams, "PortName", nullptr, &type,
                               reinterpret_cast<LPBYTE>(portBuf),
                               &portLen) == ERROR_SUCCESS &&
              type == REG_SZ) {
            std::string portUpper = toUpperCopy(std::string(portBuf));
            if (activePorts.count(portUpper) && !vidPid.empty()) {
              portToVidPid[portUpper] = vidPid;
            }
          }
          RegCloseKey(hParams);
        }
      }
      RegCloseKey(hDev);
    }
    RegCloseKey(hUsb);
  }

  for (const auto &[portUpper, portName] : activePorts) {
    SerialDeviceInfo info;
    info.port = portName;
    auto it = portToVidPid.find(portUpper);
    if (it != portToVidPid.end()) {
      info.vidPid = it->second;
    }
    devices.push_back(std::move(info));
  }
#else
  std::error_code ec;
  if (std::filesystem::exists("/dev", ec)) {
    for (const auto &entry : std::filesystem::directory_iterator("/dev", ec)) {
      std::string name = entry.path().filename().string();
      if (name.rfind("ttyACM", 0) == 0 || name.rfind("ttyUSB", 0) == 0 ||
          name.rfind("cu.usbmodem", 0) == 0 ||
          name.rfind("cu.usbserial", 0) == 0) {
        SerialDeviceInfo info;
        info.port = entry.path().string();
        devices.push_back(std::move(info));
      }
    }
  }
#endif
  return devices;
}

namespace {

// The flasher kinds stridec can run (package Flasher in strideroot), with
// the runner name `--upload-method` and target.json's flash.runner use, and
// whether the tool reaches the chip through a debug probe (`--probe`).
struct FlasherKind {
  const char *kind;
  const char *runner;
  bool probe;
};
constexpr FlasherKind kFlasherKinds[] = {
    {"openocd", "openocd", true},       {"probeRs", "probe-rs", true},
    {"picotool", "picotool", false},    {"avrdude", "avrdude", false},
    {"arduinoCli", "arduino-cli", false},
};

const FlasherKind *flasherKind(const std::string &kindOrRunner) {
  for (const auto &k : kFlasherKinds) {
    if (kindOrRunner == k.kind || kindOrRunner == k.runner) {
      return &k;
    }
  }
  return nullptr;
}

// The board's entry for a tool, or an empty one whose options all read as
// their defaults.
Flasher flasherOf(const ResolvedHardware &hw, const std::string &kind) {
  return hw.flasher(kind).value_or(Flasher{});
}

} // namespace

std::optional<uint8_t> parseAvrdudeFuseRead(const std::string &text) {
  // avrdude's "h" format: "0xff", one value per line.
  size_t start = text.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) {
    return std::nullopt;
  }
  size_t end = text.find_first_of(" \t\r\n,", start);
  std::string word = text.substr(start, end == std::string::npos
                                            ? std::string::npos
                                            : end - start);
  if (word.size() < 3 || word[0] != '0' || (word[1] != 'x' && word[1] != 'X')) {
    return std::nullopt;
  }
  unsigned value = 0;
  for (size_t i = 2; i < word.size(); ++i) {
    const char c = word[i];
    int digit = std::isdigit(static_cast<unsigned char>(c))
                    ? c - '0'
                    : (std::tolower(static_cast<unsigned char>(c)) >= 'a' &&
                       std::tolower(static_cast<unsigned char>(c)) <= 'f')
                          ? std::tolower(static_cast<unsigned char>(c)) - 'a' + 10
                          : -1;
    if (digit < 0) {
      return std::nullopt;
    }
    value = value * 16 + unsigned(digit);
    if (value > 0xFF) {
      return std::nullopt;
    }
  }
  return uint8_t(value);
}

std::string resolveFlashMethod(const ResolvedHardware &hw,
                               const BoardBuildOptions &opts) {
  if (!opts.uploadMethod.empty()) {
    const std::string explicitMethod = toLowerCopy(opts.uploadMethod);
    if (explicitMethod == "swd") {
      return "openocd";
    }
    if (const auto *k = flasherKind(opts.uploadMethod)) {
      return k->runner;
    }
    return explicitMethod;
  }
  if (opts.useProbe) {
    for (const auto &f : hw.flashers()) {
      if (const auto *k = flasherKind(f.kind); k && k->probe) {
        return k->runner;
      }
      if (isCommandFlasher(f) && f.flag("probe", false)) {
        return commandFlasherRunner(f);
      }
    }
    return "openocd";
  }
  if (auto f = hw.defaultFlasher()) {
    if (isCommandFlasher(*f)) {
      return commandFlasherRunner(*f);
    }
    const auto *k = flasherKind(f->kind);
    return k ? k->runner : f->kind;
  }
  return "";
}

namespace {

// Runs a `commandFlasher` entry: finds its program, fills in its command
// line and runs it. Everything about the tool comes from the entry.
bool runCommandFlasher(const ResolvedHardware &hw, const Flasher &flasher,
                       const std::string &cpu, const BoardBuildOptions &opts,
                       const std::filesystem::path &elfPath,
                       const std::filesystem::path &hexPath,
                       const std::string &strideRoot, std::ostream &out,
                       std::ostream &err) {
  const std::string program = flasher.string("program");
  if (program.empty()) {
    err << "stride: error: flasher '" << flasher.name << "' of '" << hw.name()
        << "' has no `program`\n";
    return false;
  }
  const std::string exe =
      findRunnerTool(program, flasher.string("tool"), strideRoot);
  if (exe.empty()) {
    err << "stride: error: " << program << " not found in PATH";
    if (!flasher.string("tool").empty()) {
      err << " or ToolManager (" << flasher.string("tool") << ")";
    }
    const std::string minVersion = flasher.string("minVersion");
    if (!minVersion.empty()) {
      err << "; install version " << minVersion << " or later";
    }
    err << "\n";
    return false;
  }

  FlashInputs inputs;
  inputs.elf = elfPath;
  inputs.hex = hexPath;
  inputs.bin = std::filesystem::path(elfPath).replace_extension(".bin");
  inputs.uf2 = std::filesystem::path(elfPath).replace_extension(".uf2");
  inputs.cpu = cpu;
  inputs.board = hw.name();
  if (commandFlasherNeedsPort(flasher)) {
    inputs.port = opts.serialPort;
    if (inputs.port.empty()) {
      std::string portErr;
      inputs.port = detectBoardSerialPort(hw, portErr);
      if (inputs.port.empty()) {
        err << "stride: error: " << portErr << "\n";
        return false;
      }
      out << "Detected " << hw.name() << " on " << inputs.port << "\n";
    }
  }

  std::vector<std::string> args;
  std::string expandErr;
  if (!expandCommandFlasherArguments(flasher, inputs, args, expandErr)) {
    err << "stride: error: " << expandErr << "\n";
    return false;
  }
  if (runRunnerSubprocess(exe, args, opts.verbose, out) != 0) {
    err << "stride: error: " << program << " failed\n";
    const std::string prepare = flasher.string("prepare");
    if (!prepare.empty()) {
      err << "hint: " << prepare << "\n";
    }
    return false;
  }
  out << "Flashed " << hw.name() << " via " << flasher.name << "\n";
  return true;
}

} // namespace

bool uploadFirmwareWithRunner(const ResolvedHardware &hw,
                              const std::string &cpu,
                              const BoardBuildOptions &opts,
                              const std::filesystem::path &elfPath,
                              const std::filesystem::path &hexPath,
                              std::ostream &out, std::ostream &err) {
  const std::string strideRoot =
      opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                              : opts.strideRoot;
  const std::string method = resolveFlashMethod(hw, opts);

  if (method == "none") {
    out << "Upload method is 'none'; skipping upload for " << hw.name() << "\n";
    return true;
  }
  if (method.empty()) {
    err << "stride: error: '" << hw.name()
        << "' declares no flashers; add a `flashers` entry (package Flasher) "
           "or pass --upload-method\n";
    return false;
  }

  if (method == "openocd") {
    return flashWithOpenOcd(hw, elfPath, opts, strideRoot, out, err);
  }

  if (!verifyConnectedBoardForFlash(hw, opts, strideRoot, out, err)) {
    return false;
  }

  auto resolvePort = [&](std::string &outPort) -> bool {
    outPort = opts.serialPort;
    if (outPort.empty()) {
      std::string portErr;
      outPort = detectBoardSerialPort(hw, portErr);
      if (outPort.empty()) {
        err << "stride: error: " << portErr << "\n";
        return false;
      }
      out << "Detected " << hw.name() << " on " << outPort << "\n";
    }
    return true;
  };

  if (method == "avrdude") {
    const std::string avrdude = findAvrTool("avrdude", strideRoot);
    if (avrdude.empty()) {
      err << "stride: error: avrdude not found in PATH or Arduino15 tools\n";
      return false;
    }
    std::string port;
    if (!resolvePort(port)) {
      return false;
    }
    const Flasher avr = flasherOf(hw, "avrdude");
    const std::string programmer = avr.string("programmer", "arduino");
    const int64_t baud = avr.integer("baud").value_or(115200);

    std::vector<std::string> baseArgs;
    std::filesystem::path confPath =
        std::filesystem::path(avrdude).parent_path().parent_path() / "etc" /
        "avrdude.conf";
    if (std::filesystem::exists(confPath)) {
      baseArgs.push_back("-C");
      baseArgs.push_back(confPath.string());
    }
    baseArgs.push_back("-p");
    baseArgs.push_back(cpu);
    baseArgs.push_back("-c");
    baseArgs.push_back(programmer);
    baseArgs.push_back("-b");
    baseArgs.push_back(std::to_string(baud));
    baseArgs.push_back("-P");
    baseArgs.push_back(port);

    // The fuses that pick the clock (CKSEL), read and checked before the
    // program built for the clock tree's settings is written. Only where the
    // programmer reads them: a bootloader such as optiboot answers every
    // fuse read with 0. Fuses are never written.
    if (avr.flag("readsFuses", false) && hasClockTree(hw)) {
      const ClockTreeResult tree = evaluateClockTree(hw);
      if (!tree.ok) {
        err << "stride: error: " << tree.error << "\n";
        return false;
      }
      for (const ClockFuse &fuse : clockFuses(hw)) {
        const std::filesystem::path readPath =
            hexPath.parent_path() / ("stride_" + fuse.fuse + ".txt");
        std::error_code ec;
        std::filesystem::remove(readPath, ec);
        std::vector<std::string> readArgs = baseArgs;
        readArgs.push_back("-U");
        readArgs.push_back(fuse.fuse + ":r:" + readPath.string() + ":h");
        std::optional<uint8_t> value;
        if (runRunnerSubprocess(avrdude, readArgs, opts.verbose, out) == 0) {
          std::ifstream in(readPath);
          std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
          value = parseAvrdudeFuseRead(text);
        }
        std::filesystem::remove(readPath, ec);
        if (!value) {
          err << "stride: error: couldn't read " << fuse.fuse << " from "
              << hw.name() << " with avrdude (programmer " << programmer
              << "), which its flasher says it can (readsFuses: on)\n";
          return false;
        }
        const std::string mismatch = checkClockFuse(hw, tree, fuse, *value);
        if (!mismatch.empty()) {
          err << "stride: error: " << mismatch << "\n";
          return false;
        }
        if (opts.verbose) {
          char text[8];
          std::snprintf(text, sizeof(text), "0x%02X", unsigned(*value));
          out << "Fuses: " << fuse.fuse << " " << text << " runs " << fuse.mux
              << " as the program expects\n";
        }
      }
    }

    std::vector<std::string> uploadArgs = baseArgs;
    uploadArgs.push_back("-D");
    uploadArgs.push_back("-U");
    uploadArgs.push_back("flash:w:" + hexPath.string() + ":i");

    if (runRunnerSubprocess(avrdude, uploadArgs, opts.verbose, out) != 0) {
      err << "stride: error: avrdude upload failed\n";
      return false;
    }
    out << "Uploaded " << hexPath.string() << " to " << hw.name() << " on "
        << port << "\n";
    return true;
  }

  if (method == "arduino-cli") {
    const std::string arduinoCli =
        findRunnerTool("arduino-cli", "ArduinoCli", strideRoot);
    if (arduinoCli.empty()) {
      err << "stride: error: arduino-cli not found in PATH or ToolManager\n";
      return false;
    }
    std::string port;
    if (!resolvePort(port)) {
      return false;
    }
    const std::string fqbn =
        flasherOf(hw, "arduinoCli").string("fqbn");
    std::vector<std::string> uploadArgs = {"upload", "-p", port, "--input-file",
                                           hexPath.string()};
    if (!fqbn.empty()) {
      uploadArgs.push_back("--fqbn");
      uploadArgs.push_back(fqbn);
    }
    if (runRunnerSubprocess(arduinoCli, uploadArgs, opts.verbose, out) != 0) {
      err << "stride: error: arduino-cli upload failed\n";
      return false;
    }
    out << "Uploaded " << hexPath.string() << " to " << hw.name() << " on "
        << port << " via arduino-cli\n";
    return true;
  }

  if (method == "probe-rs") {
    const std::string probeRs =
        findRunnerTool("probe-rs", "ProbeRs", strideRoot);
    if (probeRs.empty()) {
      err << "stride: error: probe-rs not found in PATH\n";
      return false;
    }
    const std::string chip =
        flasherOf(hw, "probeRs").string("chip", cpu);
    std::vector<std::string> uploadArgs = {"download", "--chip", chip,
                                           elfPath.string()};
    if (runRunnerSubprocess(probeRs, uploadArgs, opts.verbose, out) != 0) {
      err << "stride: error: probe-rs download failed\n";
      return false;
    }
    out << "Uploaded " << elfPath.string() << " to " << hw.name()
        << " via probe-rs\n";
    return true;
  }

  if (method == "picotool") {
    const std::string picotool =
        findRunnerTool("picotool", "Picotool", strideRoot);
    if (picotool.empty()) {
      err << "stride: error: picotool not found in PATH\n";
      return false;
    }
    std::vector<std::string> uploadArgs = {"load", "-x", elfPath.string()};
    if (runRunnerSubprocess(picotool, uploadArgs, opts.verbose, out) != 0) {
      err << "stride: error: picotool load failed\n";
      return false;
    }
    out << "Uploaded " << elfPath.string() << " to " << hw.name()
        << " via picotool\n";
    return true;
  }

  if (auto command = findCommandFlasher(hw, method)) {
    return runCommandFlasher(hw, *command, cpu, opts, elfPath, hexPath,
                             strideRoot, out, err);
  }

  err << "stride: error: unsupported upload method '" << method
      << "' (supported: avrdude, arduino-cli, openocd, probe-rs, picotool, "
         "none, or the name of one of the board's commandFlasher entries)\n";
  return false;
}

bool inspectTargetDescriptor(const BoardBuildOptions &opts,
                             TargetDescriptor &outDesc, std::string &errorMsg) {
  if (opts.inputFile.empty() || !std::filesystem::exists(opts.inputFile)) {
    errorMsg = "input file not found: '" + opts.inputFile + "'";
    return false;
  }

  const std::string strideRoot =
      opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                              : opts.strideRoot;
  std::filesystem::path inPath(opts.inputFile);
  std::string stem = inPath.stem().string();
  std::filesystem::path parentDir = inPath.parent_path();

  BoardSpec spec;
  std::string inspectErr;
  if (inspectProgramBoard(opts, spec, inspectErr)) {
    HardwareResolver resolver(strideRoot);
    std::error_code pathErr;
    auto programDir =
        std::filesystem::absolute(opts.inputFile, pathErr).parent_path();
    if (!pathErr) {
      resolver.addSearchDirectory(programDir.generic_string());
    }
    std::string hwErr;
    auto hw = resolver.resolve(spec.platformName, spec.boardName, &hwErr);
    if (!hw) {
      errorMsg = hwErr;
      return false;
    }

    std::filesystem::path hexPath =
        opts.outputFile.empty()
            ? (parentDir.empty() ? std::filesystem::path(stem + ".hex")
                                 : (parentDir / (stem + ".hex")))
            : std::filesystem::path(opts.outputFile);
    std::filesystem::path elfPath = hexPath;
    if (hexPath.extension() == ".elf") {
      hexPath.replace_extension(".hex");
    } else {
      elfPath.replace_extension(".elf");
    }

    outDesc.kind = "embedded";
    outDesc.system = spec.platformName;
    outDesc.board = hw->name();
    outDesc.framework = spec.frameworkName;
    outDesc.triple = hw->stringProperty("triple");
    outDesc.cpu = hw->stringProperty("cpu");
    outDesc.artifact = elfPath.generic_string();
    outDesc.hex = hexPath.generic_string();
    outDesc.flashRunner = resolveFlashMethod(*hw, opts);
    outDesc.baud =
        flasherOf(*hw, "avrdude").integer("baud").value_or(115200);
    if (!opts.serialPort.empty()) {
      outDesc.port = opts.serialPort;
    } else {
      std::string portErr;
      outDesc.port = detectBoardSerialPort(*hw, portErr);
    }
    outDesc.monitorType =
        (outDesc.flashRunner == "probe-rs") ? "rtt" : "serial";
    outDesc.chip =
        flasherOf(*hw, "probeRs").string("chip", outDesc.cpu);
    outDesc.svd = hw->recordString("debug", "svd", "");
    std::string explicitAdapter = hw->recordString("debug", "adapter", "");
    if (!explicitAdapter.empty()) {
      outDesc.debugAdapter = explicitAdapter;
    } else if (outDesc.flashRunner == "probe-rs") {
      outDesc.debugAdapter = "probe-rs";
    } else if (outDesc.flashRunner == "openocd" ||
               outDesc.triple.find("thumb") != std::string::npos ||
               outDesc.triple.find("arm") != std::string::npos) {
      outDesc.debugAdapter = "cortex-debug";
    } else if (outDesc.triple == "avr") {
      outDesc.debugAdapter = "avr-gdb";
    } else {
      outDesc.debugAdapter = "none";
    }
    return true;
  }

  // Desktop / JIT target (no hardware board).
  std::filesystem::path objPath =
      opts.outputFile.empty()
          ? (parentDir.empty() ? std::filesystem::path(stem + ".o")
                               : (parentDir / (stem + ".o")))
          : std::filesystem::path(opts.outputFile);
  outDesc.kind = "desktop";
  outDesc.system = "Desktop";
  outDesc.board = "Host";
  outDesc.framework = "Desktop";
  outDesc.triple = "host";
  outDesc.cpu = "generic";
  outDesc.artifact = objPath.generic_string();
  outDesc.hex.clear();
  outDesc.flashRunner = "none";
  outDesc.port.clear();
  outDesc.baud = 0;
  outDesc.monitorType = "stdio";
  outDesc.debugAdapter = defaultDesktopDebugAdapter();
  outDesc.chip.clear();
  outDesc.svd.clear();
  return true;
}

std::string targetDescriptorToJson(const TargetDescriptor &desc) {
  std::ostringstream ss;
  ss << "{\n"
     << "  \"kind\": \"" << escapeJsonString(desc.kind) << "\",\n"
     << "  \"system\": \"" << escapeJsonString(desc.system) << "\",\n"
     << "  \"board\": \"" << escapeJsonString(desc.board) << "\",\n"
     << "  \"framework\": \"" << escapeJsonString(desc.framework) << "\",\n"
     << "  \"triple\": \"" << escapeJsonString(desc.triple) << "\",\n"
     << "  \"cpu\": \"" << escapeJsonString(desc.cpu) << "\",\n"
     << "  \"artifact\": \"" << escapeJsonString(desc.artifact) << "\",\n"
     << "  \"hex\": \"" << escapeJsonString(desc.hex) << "\",\n"
     << "  \"flash\": {\n"
     << "    \"runner\": \"" << escapeJsonString(desc.flashRunner) << "\",\n"
     << "    \"port\": \"" << escapeJsonString(desc.port) << "\",\n"
     << "    \"baud\": " << desc.baud << "\n"
     << "  },\n"
     << "  \"monitor\": {\n"
     << "    \"type\": \"" << escapeJsonString(desc.monitorType) << "\",\n"
     << "    \"port\": \"" << escapeJsonString(desc.port) << "\",\n"
     << "    \"baud\": " << desc.baud << "\n"
     << "  },\n"
     << "  \"debug\": {\n"
     << "    \"adapter\": \"" << escapeJsonString(desc.debugAdapter) << "\",\n"
     << "    \"program\": \"" << escapeJsonString(desc.artifact) << "\",\n"
     << "    \"chip\": \"" << escapeJsonString(desc.chip) << "\",\n"
     << "    \"svd\": \"" << escapeJsonString(desc.svd) << "\"\n"
     << "  }\n"
     << "}\n";
  return ss.str();
}

// Where a desktop program's CMake project goes: --project-dir, else
// <program>_desktop beside the output (-o), else beside the source
std::filesystem::path desktopProjectDir(const BoardBuildOptions &opts) {
  if (!opts.projectDir.empty()) {
    return opts.projectDir;
  }
  std::filesystem::path inPath(opts.inputFile);
  const std::string dirName = inPath.stem().string() + "_desktop";
  std::filesystem::path base = opts.outputFile.empty()
                                   ? inPath.parent_path()
                                   : std::filesystem::path(opts.outputFile)
                                         .parent_path();
  return base.empty() ? std::filesystem::path(dirName) : base / dirName;
}

bool buildDesktopTarget(const BoardBuildOptions &opts, std::ostream &out,
                        std::ostream &err) {
  if (opts.inputFile.empty() || !std::filesystem::exists(opts.inputFile)) {
    err << "stride: error: input file not found: '" << opts.inputFile << "'\n";
    return false;
  }

  const std::string strideRoot =
      opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                              : opts.strideRoot;
  std::filesystem::path inPath(opts.inputFile);
  std::string stem = inPath.stem().string();
  std::filesystem::path outObj =
      opts.outputFile.empty()
          ? (inPath.parent_path().empty() ? std::filesystem::path(stem + ".o")
                                          : (inPath.parent_path() / (stem + ".o")))
          : std::filesystem::path(opts.outputFile);
  std::filesystem::path outHdr = outObj;
  outHdr.replace_extension(".h");

  std::error_code ec;
  if (outObj.has_parent_path()) {
    std::filesystem::create_directories(outObj.parent_path(), ec);
  }

  StrideEnvironment env(strideRoot);
  env.setOptimizationLevel(opts.optimizationLevel);
  env.setStrict(opts.strict);
  env.setValidate(opts.validate);
  env.setBoundsCheck(opts.boundsCheck);
  // The functions the generated header declares
  env.setHostInterface(true);
  for (const auto &inc : opts.includeDirs) {
    env.addIncludePath(inc);
  }
  if (opts.noDefaultFeatures) {
    env.setUseDefaultFeatures(false);
  }
  for (const auto &f : opts.disabledFeatures) {
    env.disableFeature(f);
  }
  for (const auto &f : opts.featureToggles) {
    if (auto ferr = env.enableFeature(f)) {
      err << "stride: error: " << llvm::toString(std::move(ferr)) << "\n";
      return false;
    }
  }

  if (!env.generateIr(opts.inputFile, false)) {
    err << "stride: error: Stride desktop compilation failed\n";
    return false;
  }
  // The table of domains a runtime runs (stride_domain_table.h)
  if (!env.emitDomainTable()) {
    err << "stride: error: could not add the domain table\n";
    return false;
  }
  if (!env.emitObjectFile(outObj.string(), "", "", "", "", "")) {
    err << "stride: error: failed to emit host object file: " << outObj.string()
        << "\n";
    return false;
  }

  std::string hdr = env.generateCHeaderString();
  if (!hdr.empty()) {
    std::ofstream hf(outHdr, std::ios::binary);
    if (hf) {
      hf << hdr;
    }
  }

  TargetDescriptor desc;
  std::string descErr;
  if (inspectTargetDescriptor(opts, desc, descErr)) {
    std::filesystem::path manifestPath = outObj;
    manifestPath.replace_extension(".target.json");
    writeTargetManifestFile(manifestPath, desc, opts.verbose, out, err);
  }

  out << "Built desktop target: " << outObj.string() << "\n";

  if (!opts.noProject) {
    DesktopProjectOptions project;
    project.name = stem;
    project.projectDir = desktopProjectDir(opts);
    project.strideRoot = strideRoot;
    project.framework = desktopFrameworkName();
    project.library = opts.library;
    project.verbose = opts.verbose;
    if (!writeDesktopProject(env, project, out, err)) {
      return false;
    }
  }
  return true;
}

int runBoardMonitor(const BoardBuildOptions &opts, std::ostream &out,
                    std::ostream &err) {
  TargetDescriptor desc;
  std::string descErr;
  if (inspectTargetDescriptor(opts, desc, descErr) && !desc.port.empty()) {
    const int baud =
        (opts.monitorBaud > 0) ? opts.monitorBaud
                               : (desc.baud > 0 ? desc.baud : 115200);
    if (desc.monitorType == "serial") {
      return streamSerialMonitor(desc.port, baud, out, err);
    }
    out << "Monitor ready (" << desc.monitorType << "): " << desc.port
        << " @ " << baud << " baud\n";
    return 0;
  }
  err << "stride: warning: no monitor port available"
      << (descErr.empty() ? "" : (": " + descErr)) << "\n";
  return 0;
}

int runUnifiedCommand(const std::vector<std::string> &args,
                      const std::string &strideRoot, const std::string &mode,
                      std::ostream &out, std::ostream &err) {
  BoardBuildOptions opts;
  bool showHelp = false;
  if (!parseUnifiedOptions(args, strideRoot, mode, opts, showHelp, err)) {
    return 1;
  }
  if (showHelp) {
    printUnifiedHelp(out, mode);
    return 0;
  }
  if (opts.inputFile.empty()) {
    err << "stride: error: no input file specified\n";
    return 1;
  }
  if (!std::filesystem::exists(opts.inputFile)) {
    err << "stride: error: input file not found: '" << opts.inputFile << "'\n";
    return 1;
  }

  BoardSpec spec;
  std::string inspectErr;
  const bool isBoard = inspectProgramBoard(opts, spec, inspectErr);

  if (isBoard) {
    if (!buildBoardFirmware(opts, out, err)) {
      return 1;
    }
    const bool shouldMonitor =
        (mode == "run" && !opts.noMonitor) || (mode == "flash" && opts.monitor);
    if (shouldMonitor) {
      return runBoardMonitor(opts, out, err);
    }
    return 0;
  }

  // Desktop / JIT target
  if (mode == "flash") {
    out << "Note: '" << opts.inputFile
        << "' targets desktop/JIT (no hardware board); building target.\n";
  }
  if (!buildDesktopTarget(opts, out, err)) {
    return 1;
  }
  // Run what a user ships: the project's executable, built with CMake
  if (mode == "run" && !opts.noProject && !opts.library) {
    const std::string cmake = findCMake();
    if (!cmake.empty()) {
      const int status = runDesktopProject(
          desktopProjectDir(opts),
          std::filesystem::path(opts.inputFile).stem().string(), cmake,
          opts.verbose, out, err);
      return status < 0 ? 1 : status;
    }
    err << "stride: warning: CMake was not found (set STRIDE_CMAKE or put "
           "cmake on PATH); running the program in the JIT instead, where "
           "only the loop and timer domains run\n";
  }
  if (mode == "run") {
    const std::string effectiveRoot =
        opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                                : opts.strideRoot;
    StrideEnvironment env(effectiveRoot);
    env.setOptimizationLevel(opts.optimizationLevel);
    env.setStrict(opts.strict);
    env.setValidate(opts.validate);
    env.setBoundsCheck(opts.boundsCheck);
    for (const auto &inc : opts.includeDirs) {
      env.addIncludePath(inc);
    }
    if (opts.noDefaultFeatures) {
      env.setUseDefaultFeatures(false);
    }
    for (const auto &f : opts.disabledFeatures) {
      env.disableFeature(f);
    }
    for (const auto &f : opts.featureToggles) {
      if (auto ferr = env.enableFeature(f)) {
        err << "stride: error: " << llvm::toString(std::move(ferr)) << "\n";
        return 1;
      }
    }

    if (!env.generateIr(opts.inputFile, false)) {
      err << "stride: error: failed to compile '" << opts.inputFile
          << "' for JIT execution\n";
      return 1;
    }
    if (!env.compileInMemory()) {
      err << "stride: error: failed to JIT-compile '" << opts.inputFile
          << "'\n";
      return 1;
    }
    out << "Running desktop JIT target: " << opts.inputFile << "\n";
    struct DesktopDomainInstance {
      std::string name;
      void *state = nullptr;
    };
    std::vector<DesktopDomainInstance> runnable;
    const std::string rootDomain = ASTQuery::getRootDomainName(
        env.trees().empty() ? nullptr : env.trees().front());
    for (const auto &layout : env.getStateLayouts()) {
      if (layout.domain == rootDomain) continue;
      auto procArgs = env.getFunctionArgs(layout.domain + "_process");
      bool onlyStateArgs = !procArgs.empty();
      for (const auto &a : procArgs) {
        if (a.role != strd::FunctionArgInfo::Role::State) {
          onlyStateArgs = false;
          break;
        }
      }
      if (!onlyStateArgs) continue;
      void *st = env.allocateState(layout.domain);
      if (!env.getFunctionArgs(layout.domain + "_init").empty()) {
        env.stepTick(layout.domain + "_init", st);
      }
      runnable.push_back({layout.domain, st});
    }
    if (!runnable.empty()) {
      auto writer = [](void *ctx, const char *data, int32_t len, bool eol) {
        auto *os = static_cast<std::ostream *>(ctx);
        if (data && len > 0) os->write(data, len);
        if (eol) os->put('\n');
        os->flush();
      };
      stride_runtime_set_writer(writer, &out);
      g_stopSerialMonitor.store(false);
#ifdef _WIN32
      SetConsoleCtrlHandler(consoleMonitorCtrlHandler, TRUE);
#else
      auto prevSig = std::signal(SIGINT, posixMonitorSigIntHandler);
#endif
      out << "Press Ctrl+C to stop.\n";
      out.flush();
      auto nextTick = std::chrono::steady_clock::now();
      while (!g_stopSerialMonitor.load()) {
        for (auto &dom : runnable) {
          env.stepTick(dom.name, dom.state);
        }
        nextTick += std::chrono::milliseconds(1);
        std::this_thread::sleep_until(nextTick);
      }
#ifdef _WIN32
      SetConsoleCtrlHandler(consoleMonitorCtrlHandler, FALSE);
#else
      std::signal(SIGINT, prevSig);
#endif
      stride_runtime_set_writer(nullptr, nullptr);
    }
    for (auto &dom : runnable) {
      env.deallocateState(dom.state);
    }
  }
  return 0;
}

int runDevicesCommand(const std::vector<std::string> &args, std::ostream &out,
                      std::ostream &err) {
  return runDevicesCommand(args, ASTFunctions::getDefaultStrideRoot(), out, err);
}

int runDevicesCommand(const std::vector<std::string> &args,
                      const std::string &strideRoot, std::ostream &out,
                      std::ostream &err) {
  bool json = false;
  ProbeOptions probeOpts;
  probeOpts.strideRoot = strideRoot;

  for (const auto &arg : args) {
    if (arg == "-h" || arg == "--help") {
      out << "Usage: stride devices [--json] [--no-probe] [--strideroot=<dir>] [-v]\n\n"
          << "List connected serial/hardware devices, probe board identity, and desktop host target.\n";
      return 0;
    } else if (arg == "--json") {
      json = true;
    } else if (arg == "--no-probe") {
      probeOpts.activeProbe = false;
    } else if (arg == "-v" || arg == "--verbose") {
      probeOpts.verbose = true;
    } else if (arg.rfind("--strideroot=", 0) == 0) {
      probeOpts.strideRoot = arg.substr(13);
    } else {
      err << "stride: error: unknown option '" << arg
          << "' for 'stride devices'\n";
      return 1;
    }
  }

  std::vector<ProbedDevice> devices =
      probeConnectedDevices(probeOpts, probeOpts.verbose ? &out : nullptr);

  auto writeJsonStringArray = [&](const std::vector<std::string> &items) {
    out << "[";
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0) {
        out << ", ";
      }
      out << "\"" << escapeJsonString(items[i]) << "\"";
    }
    out << "]";
  };

  if (json) {
    out << "{\n  \"devices\": [\n"
        << "    { \"kind\": \"desktop\", \"id\": \"localhost\", \"name\": "
           "\"Host Desktop\" }";
    for (const auto &dev : devices) {
      out << ",\n    { \"kind\": \"" << escapeJsonString(dev.kind)
          << "\", \"port\": \"" << escapeJsonString(dev.port)
          << "\", \"vidPid\": \"" << escapeJsonString(dev.vidPid)
          << "\", \"description\": \"" << escapeJsonString(dev.description)
          << "\", \"boards\": ";
      writeJsonStringArray(dev.boards);
      out << ", \"device\": \"" << escapeJsonString(dev.device)
          << "\", \"platforms\": ";
      writeJsonStringArray(dev.platforms);
      out << ", \"probe\": \"" << escapeJsonString(dev.probeMethod)
          << "\", \"confirmed\": " << (dev.confirmed ? "true" : "false")
          << " }";
    }
    out << "\n  ]\n}\n";
  } else {
    out << "Available Targets & Devices:\n"
        << "  - localhost (Host Desktop)\n";
    if (devices.empty()) {
      out << "  (No connected hardware devices detected)\n";
    } else {
      for (const auto &dev : devices) {
        out << "  - ";
        if (!dev.port.empty()) {
          out << dev.port;
        } else if (!dev.vidPid.empty()) {
          out << "USB";
        } else {
          out << "Probe";
        }
        if (!dev.vidPid.empty()) {
          out << " [USB " << dev.vidPid << "]";
        }
        if (dev.confirmed && !dev.boards.empty()) {
          out << " -> " << dev.boards.front();
          if (!dev.device.empty() || !dev.platforms.empty()) {
            out << " (";
            if (!dev.device.empty()) {
              out << dev.device;
            }
            if (!dev.platforms.empty()) {
              if (!dev.device.empty()) {
                out << ", ";
              }
              out << "platform: ";
              for (size_t i = 0; i < dev.platforms.size(); ++i) {
                if (i > 0) out << "/";
                out << dev.platforms[i];
              }
            }
            out << ")";
          }
          if (!dev.probeMethod.empty()) {
            out << " [confirmed via " << dev.probeMethod << "]";
          }
        } else if (!dev.boards.empty()) {
          out << " -> candidates: ";
          for (size_t i = 0; i < dev.boards.size(); ++i) {
            if (i > 0) out << ", ";
            out << dev.boards[i];
          }
        }
        out << "\n";
      }
    }
  }
  return 0;
}

int runDebugConfigCommand(const std::vector<std::string> &args,
                          const std::string &strideRoot, std::ostream &out,
                          std::ostream &err) {
  BoardBuildOptions opts;
  opts.strideRoot = strideRoot;
  bool json = false;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &arg = args[i];
    if (arg == "-h" || arg == "--help") {
      out << "Usage: stride debug-config [--json] [options] <file.stride>\n\n"
          << "Inspect target deployment and debug configuration for a Stride "
             "program.\n";
      return 0;
    } else if (arg == "--json") {
      json = true;
    } else if (arg.rfind("--boardOverride=", 0) == 0) {
      opts.boardOverride = arg.substr(16);
    } else if (arg.rfind("--port=", 0) == 0) {
      opts.serialPort = arg.substr(7);
    } else if (arg.rfind("--strideroot=", 0) == 0) {
      opts.strideRoot = arg.substr(13);
    } else if (arg == "-o" && i + 1 < args.size()) {
      opts.outputFile = args[++i];
    } else if (!arg.empty() && arg[0] == '-') {
      err << "stride: error: unknown option '" << arg
          << "' for 'stride debug-config'\n";
      return 1;
    } else {
      opts.inputFile = arg;
    }
  }

  if (opts.inputFile.empty()) {
    err << "stride: error: no input file specified\n";
    return 1;
  }

  TargetDescriptor desc;
  std::string errMsg;
  if (!inspectTargetDescriptor(opts, desc, errMsg)) {
    err << "stride: error: " << errMsg << "\n";
    return 1;
  }

  if (json) {
    out << targetDescriptorToJson(desc);
  } else {
    out << "Target: " << desc.kind << " (" << desc.board << " / " << desc.system
        << ")\n"
        << "Artifact: " << desc.artifact << "\n"
        << "Flash runner: " << desc.flashRunner << "\n"
        << "Monitor: " << desc.monitorType
        << (desc.port.empty() ? "" : (" on " + desc.port)) << "\n"
        << "Debug adapter: " << desc.debugAdapter << "\n";
  }
  return 0;
}

} // namespace strd
