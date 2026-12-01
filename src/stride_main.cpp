/*
    Stride is licensed under the terms of the 3-clause BSD license.

    Copyright (C) 2017-2026. The Regents of the University of California.
    All rights reserved.

    Unified Stride CLI Toolchain Front-end ('stride').
*/

#include "stridec/driver.hpp"
#include "stridec/board_builder.hpp"
#include "stride/stridegen/componentintegrity.hpp"
#include "stride/stridegen/componentmanifest.hpp"
#include "stride/stridegen/componentregistry.hpp"
#include "stride/stridegen/stridesystem.hpp"
#include "stride/stridegen/toolmanager.hpp"
#include "stride/utils/astfunctions.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace {

void printUsage(const std::string &prog) {
  std::cout
      << "Stride Toolchain Manager & Driver ('stride')\n\n"
      << "Usage:\n"
      << "  " << prog << " <command> [arguments...]\n"
      << "  " << prog << " <file.stride> [compiler options...] (direct compilation)\n\n"
      << "Commands:\n"
      << "  compile [options] <files...>  Ahead-Of-Time compile Stride sources to object/header/archive\n"
      << "  build [options] <file.stride> Compile and package board firmware or desktop target\n"
      << "  flash [options] <file.stride> Build firmware and upload it to a connected board\n"
      << "  run [options] <file.stride>   Build and run a desktop target or flash & monitor a board\n"
      << "  devices [--json]              List connected serial devices and desktop target\n"
      << "  debug-config [--json] <file>  Print deployment and debug configuration\n"
      << "  system list                   List systems and platforms available in STRIDEROOT\n"
      << "  system upgrade [dir] [ver]    Upgrade 'use <System> version' in files within a folder\n"
      << "  component <subcommand>        Manage external Stride components (list, check, init, pack, verify, install, uninstall)\n"
      << "  tool list                     List local hardware and tool templates\n"
      << "  env <subcommand>              Manage virtual Stride environments (create, activate, deactivate, status)\n"
      << "  tool generate                 Generate all local hardware/tool configurations\n"
      << "  doctor                        Verify environment, STRIDEROOT, and dependencies\n"
      << "  setup vscode                  Install or update the bundled Stride VS Code extension\n\n"
      << "Options:\n"
      << "  -h, --help                    Show this help message\n"
      << "  -v, --version                 Display version and active STRIDEROOT\n\n"
      << "Run '" << prog << " compile --help', '" << prog << " build --help' or '" << prog
      << " flash --help' for command-specific options.\n";
}

int handleEnvCommand(const std::vector<std::string> &args, const std::string &strideRoot) {
  std::string sub = args.empty() ? "status" : args[0];

  auto detectShell = [&](const std::vector<std::string> &a) -> std::string {
    for (size_t i = 1; i < a.size(); ++i) {
      if (a[i] == "--shell" && i + 1 < a.size()) {
        return a[i + 1];
      }
      if (a[i].rfind("--shell=", 0) == 0) {
        return a[i].substr(8);
      }
    }
#if defined(_WIN32)
    return "pwsh";
#else
    if (const char *sh = std::getenv("SHELL")) {
      std::string s(sh);
      if (s.find("fish") != std::string::npos) return "fish";
    }
    return "bash";
#endif
  };

  if (sub == "create") {
    std::string dirArg = ".stride_env";
    bool isolated = true;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--no-isolate") isolated = false;
      else if (!args[i].empty() && args[i][0] != '-') dirArg = args[i];
    }
    std::error_code ec;
    std::filesystem::path envPath = std::filesystem::weakly_canonical(
        std::filesystem::absolute(dirArg, ec), ec);
    if (ec || envPath.empty()) {
      envPath = std::filesystem::path(dirArg);
    }
    std::filesystem::create_directories(envPath / "components", ec);
    std::filesystem::create_directories(envPath / "trusted_keys", ec);
    std::filesystem::create_directories(envPath / ".strdcache", ec);
    if (ec) {
      std::cerr << "stride env create: failed to create directories: " << ec.message() << "\n";
      return 1;
    }
    std::ofstream out(envPath / "Env.stride", std::ios::trunc);
    if (!out) {
      std::cerr << "stride env create: failed to write Env.stride\n";
      return 1;
    }
    out << "strideEnvironment Env {\n"
        << "    isolated: " << (isolated ? "on" : "off") << "\n"
        << "}\n";
    std::cout << "Created Stride virtual environment at: " << envPath.string()
              << " (isolated: " << (isolated ? "on" : "off") << ")\n"
              << "Activate it in your shell:\n"
              << "  PowerShell: Invoke-Expression (& stride env activate \"" << envPath.string() << "\")\n"
              << "  Bash/Zsh:   eval \"$(stride env activate \"" << envPath.string() << "\")\"\n";
    return 0;
  }

  if (sub == "activate") {
    std::string dirArg;
    bool noPrompt = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--shell" && i + 1 < args.size()) {
        ++i;
      } else if (args[i].rfind("--shell=", 0) == 0) {
        continue;
      } else if (args[i] == "--no-prompt") {
        noPrompt = true;
      } else if (!args[i].empty() && args[i][0] != '-') {
        dirArg = args[i];
      }
    }
    std::string resolvedDir;
    if (!dirArg.empty()) {
      resolvedDir = dirArg;
    } else {
      resolvedDir = strd::ComponentRegistry::findLocalEnvironmentDir({});
      if (resolvedDir.empty()) {
        resolvedDir = ".stride_env";
      }
    }
    std::error_code ec;
    std::filesystem::path envPath = std::filesystem::weakly_canonical(
        std::filesystem::absolute(resolvedDir, ec), ec);
    if (!std::filesystem::exists(envPath, ec) || !std::filesystem::is_directory(envPath, ec)) {
      std::cerr << "stride env activate: environment directory not found: "
                << resolvedDir << "\n"
                << "Run 'stride env create' first.\n";
      return 1;
    }
    std::string envLabel = envPath.filename().string();
    if (envLabel == ".stride_env" && !envPath.parent_path().filename().empty()) {
      envLabel = envPath.parent_path().filename().string();
    }
    std::string shell = detectShell(args);
    std::string envStr = envPath.generic_string();
    if (shell == "pwsh" || shell == "powershell") {
      std::cout << "$env:STRIDE_ENV = \"" << envStr << "\"\n";
      if (!noPrompt) {
        std::cout << "if (-not (Test-Path Function:\\_stride_old_prompt)) { "
                     "if (Test-Path Function:\\prompt) { "
                     "Copy-Item Function:\\prompt Function:\\_stride_old_prompt } }\n"
                  << "function global:prompt { \"(" << envLabel
                  << ") \" + $(if (Test-Path Function:\\_stride_old_prompt) { _stride_old_prompt } "
                     "else { \"PS $($executionContext.SessionState.Path.CurrentLocation)> \" }) }\n";
      }
    } else if (shell == "cmd") {
      std::cout << "set STRIDE_ENV=" << envPath.string() << "\n";
      if (!noPrompt) {
        std::cout << "if not defined _STRIDE_OLD_PROMPT set \"_STRIDE_OLD_PROMPT=%PROMPT%\"\n"
                  << "if defined _STRIDE_OLD_PROMPT (set \"PROMPT=(" << envLabel
                  << ") %_STRIDE_OLD_PROMPT%\") else (set \"PROMPT=(" << envLabel
                  << ") $P$G\")\n";
      }
    } else if (shell == "fish") {
      std::cout << "set -gx STRIDE_ENV \"" << envStr << "\"\n";
      if (!noPrompt) {
        std::cout << "if not functions -q _stride_old_fish_prompt; "
                     "functions -c fish_prompt _stride_old_fish_prompt; end\n"
                  << "function fish_prompt; echo -n \"(" << envLabel
                  << ") \"; _stride_old_fish_prompt; end\n";
      }
    } else {
      std::cout << "export STRIDE_ENV=\"" << envStr << "\"\n";
      if (!noPrompt) {
        std::cout << "if [ -z \"${_STRIDE_OLD_PS1+x}\" ]; then _STRIDE_OLD_PS1=\"$PS1\"; fi\n"
                  << "PS1=\"(" << envLabel << ") $_STRIDE_OLD_PS1\"\n";
      }
    }
    return 0;
  }

  if (sub == "deactivate") {
    std::string shell = detectShell(args);
    if (shell == "pwsh" || shell == "powershell") {
      std::cout << "Remove-Item Env:STRIDE_ENV -ErrorAction SilentlyContinue\n"
                << "if (Test-Path Function:\\_stride_old_prompt) { "
                   "Copy-Item Function:\\_stride_old_prompt Function:\\prompt -Force; "
                   "Remove-Item Function:\\_stride_old_prompt }\n";
    } else if (shell == "cmd") {
      std::cout << "set STRIDE_ENV=\n"
                << "if defined _STRIDE_OLD_PROMPT (set \"PROMPT=%_STRIDE_OLD_PROMPT%\" & set _STRIDE_OLD_PROMPT=)\n";
    } else if (shell == "fish") {
      std::cout << "set -e STRIDE_ENV\n"
                << "if functions -q _stride_old_fish_prompt; "
                   "functions -c _stride_old_fish_prompt fish_prompt; "
                   "functions -e _stride_old_fish_prompt; end\n";
    } else {
      std::cout << "unset STRIDE_ENV\n"
                << "if [ -n \"${_STRIDE_OLD_PS1+x}\" ]; then "
                   "PS1=\"$_STRIDE_OLD_PS1\"; unset _STRIDE_OLD_PS1; fi\n";
    }
    return 0;
  }

  if (sub == "status" || sub == "info") {
    strd::ComponentRegistry reg;
    strd::ComponentDiscoveryOptions opts;
    opts.strideRoot = strideRoot;
    std::vector<std::string> errs;
    reg.discover(opts, &errs);
    if (!reg.activeEnvironment()) {
      std::cout << "No active Stride virtual environment (using global/STRIDEROOT).\n";
      return 0;
    }
    const auto &env = *reg.activeEnvironment();
    std::cout << "Active Stride Environment: " << env.envRoot << "\n"
              << "  isolated: " << (env.isolated ? "on" : "off") << "\n"
              << "  components (" << reg.allComponents().size() << "):\n";
    for (const auto &c : reg.allComponents()) {
      std::cout << "    - " << c.name << " (" << c.version << ") ["
                << strd::componentKindName(c.kind) << "]\n";
    }
    return 0;
  }

  std::cerr << "Unknown env subcommand '" << sub
            << "'. Use create, activate, deactivate, or status.\n";
  return 1;
}

int handleComponentCommand(const std::vector<std::string> &args, const std::string &strideRoot) {
  std::string sub = args.empty() ? "list" : args[0];
  if (sub == "list") {
    bool onlyHardware = false;
    bool onlyCode = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--hardware") onlyHardware = true;
      else if (args[i] == "--code") onlyCode = true;
    }
    strd::ComponentRegistry reg;
    strd::ComponentDiscoveryOptions opts;
    opts.strideRoot = strideRoot;
    std::vector<std::string> errs;
    reg.discover(opts, &errs);
    std::cout << "Installed Stride Components:\n";
    if (reg.allComponents().empty()) {
      std::cout << "  (None found)\n";
    }
    for (const auto &c : reg.allComponents()) {
      if (onlyHardware && !c.providesHardware()) continue;
      if (onlyCode && !c.providesCode()) continue;
      std::cout << "  - " << c.name << " (" << c.version << ") ["
                << strd::componentKindName(c.kind) << "] -> " << c.rootDir << "\n";
    }
    for (const auto &e : errs) {
      std::cerr << "  [WARN] " << e << "\n";
    }
    return 0;
  }
  if (sub == "check") {
    std::filesystem::path dir = args.size() >= 2 ? args[1] : std::filesystem::current_path();
    std::filesystem::path manifestPath =
        dir.filename() == "Component.stride" ? dir : (dir / "Component.stride");
    strd::ComponentManifest m;
    std::string err;
    if (!strd::parseComponentManifest(manifestPath.generic_string(), m, err)) {
      std::cerr << "stride component check: error: " << err << "\n";
      return 1;
    }
    if (!m.requiredTools.empty()) {
      strd::ToolManager tm(strideRoot);
      for (const auto &tool : m.requiredTools) {
        if (tm.findTool(tool).empty()) {
          std::cerr << "stride component check: warning: required tool '" << tool
                    << "' not found in ToolManager\n";
        }
      }
    }
    std::cout << "[OK] Valid " << strd::componentKindName(m.kind)
              << " component: " << m.name << " (" << m.version << ")\n";
    return 0;
  }
  if (sub == "pack") {
    std::filesystem::path dir = args.size() >= 2 ? args[1] : std::filesystem::current_path();
    strd::ComponentManifest m;
    std::string err;
    if (!strd::parseComponentManifest((dir / "Component.stride").generic_string(), m, err)) {
      std::cerr << "stride component pack: error: " << err << "\n";
      return 1;
    }
    if (!strd::generateComponentChecksums(dir.generic_string(), err)) {
      std::cerr << "stride component pack: error: " << err << "\n";
      return 1;
    }
    std::string outArchive = m.name + "-" + m.version + ".stridecomp";
    for (size_t i = 2; i + 1 < args.size(); ++i) {
      if (args[i] == "-o") outArchive = args[i + 1];
    }
    std::string cmd = "cmake -E tar czf \"" + outArchive + "\" -- \"" + dir.generic_string() + "\"";
    if (std::system(cmd.c_str()) != 0) {
      std::cerr << "stride component pack: error creating archive " << outArchive << "\n";
      return 1;
    }
    std::cout << "[OK] Packed " << outArchive << " (with checksums.sha256)\n";
    return 0;
  }
  if (sub == "verify") {
    std::filesystem::path dir = args.size() >= 2 ? args[1] : std::filesystem::current_path();
    bool requireSig = false;
    std::string keyringDir;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--verify-sig") requireSig = true;
      else if (args[i] == "--keyring" && i + 1 < args.size()) keyringDir = args[++i];
    }
    strd::ComponentManifest m;
    std::string err;
    if (!strd::parseComponentManifest((dir / "Component.stride").generic_string(), m, err)) {
      std::cerr << "stride component verify: error: " << err << "\n";
      return 1;
    }
    if (!strd::verifyComponentChecksums(dir.generic_string(), err)) {
      std::cerr << "stride component verify: error: " << err << "\n";
      return 1;
    }
    if (!strd::verifyComponentSignature(dir.generic_string(), keyringDir, requireSig, err)) {
      std::cerr << "stride component verify: error: " << err << "\n";
      return 1;
    }
    if (std::filesystem::exists(m.nativeDir())) {
      for (const auto &entry : std::filesystem::recursive_directory_iterator(m.nativeDir())) {
        if (!entry.is_regular_file()) continue;
        std::vector<std::string> flagged;
        if (strd::auditNativeBinary(entry.path().generic_string(), flagged, err) && !flagged.empty()) {
          std::cout << "  [AUDIT] " << entry.path().filename().string() << " references OS APIs:";
          for (const auto &api : flagged) std::cout << " " << api;
          std::cout << "\n";
        }
      }
    }
    std::cout << "[OK] Verified " << m.name << " (" << m.version << ")\n";
    return 0;
  }
  if (sub == "install") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride component install <dir> [--global] [--env <dir>] [--verify-sig]\n";
      return 1;
    }
    std::filesystem::path srcDir(args[1]);
    bool globalInstall = false;
    bool verifySig = false;
    std::string envDir;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--global") globalInstall = true;
      else if (args[i] == "--verify-sig") verifySig = true;
      else if (args[i] == "--env" && i + 1 < args.size()) envDir = args[++i];
    }
    strd::ComponentManifest m;
    std::string err;
    if (!strd::parseComponentManifest((srcDir / "Component.stride").generic_string(), m, err)) {
      std::cerr << "stride component install: error: " << err << "\n";
      return 1;
    }
    if (std::filesystem::exists(srcDir / "checksums.sha256") &&
        !strd::verifyComponentChecksums(srcDir.generic_string(), err)) {
      std::cerr << "stride component install: error: " << err << "\n";
      return 1;
    }
    if (!strd::verifyComponentSignature(srcDir.generic_string(), "", verifySig, err)) {
      std::cerr << "stride component install: error: " << err << "\n";
      return 1;
    }
    std::filesystem::path destBase;
    if (!envDir.empty()) {
      destBase = std::filesystem::path(envDir) / "components";
    } else if (globalInstall) {
      destBase = std::filesystem::path(strideRoot) / "components";
    } else {
      destBase = std::filesystem::path(strd::ComponentRegistry::defaultUserComponentsDir());
    }
    std::filesystem::path dest = destBase / m.name / m.version;
    std::error_code ec;
    std::filesystem::remove_all(dest, ec);
    std::filesystem::create_directories(dest.parent_path(), ec);
    std::filesystem::copy(srcDir, dest, std::filesystem::copy_options::recursive, ec);
    if (ec) {
      std::cerr << "stride component install: copy failed: " << ec.message() << "\n";
      return 1;
    }
    std::cout << "[OK] Installed " << m.name << " (" << m.version << ") ["
              << strd::componentKindName(m.kind) << "] to " << dest.string() << "\n";
    return 0;
  }
  if (sub == "uninstall") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride component uninstall <name>[@<version>] [--global] [--env <dir>]\n";
      return 1;
    }
    std::string spec = args[1];
    bool globalInstall = false;
    std::string envDir;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--global") globalInstall = true;
      else if (args[i] == "--env" && i + 1 < args.size()) envDir = args[++i];
    }
    std::string name = spec;
    std::string ver;
    if (auto at = spec.find('@'); at != std::string::npos) {
      name = spec.substr(0, at);
      ver = spec.substr(at + 1);
    }
    std::filesystem::path base = !envDir.empty()
                                     ? (std::filesystem::path(envDir) / "components")
                                     : (globalInstall ? (std::filesystem::path(strideRoot) / "components")
                                                      : std::filesystem::path(strd::ComponentRegistry::defaultUserComponentsDir()));
    std::filesystem::path target = ver.empty() ? (base / name) : (base / name / ver);
    std::error_code ec;
    if (!std::filesystem::exists(target, ec)) {
      std::cerr << "stride component uninstall: not installed: " << target.string() << "\n";
      return 1;
    }
    std::filesystem::remove_all(target, ec);
    std::cout << "[OK] Uninstalled " << spec << "\n";
    return 0;
  }
  if (sub == "init") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride component init <name>\n";
      return 1;
    }
    std::string compName = args[1];
    std::string nsName = compName;
    if (!nsName.empty()) {
      nsName[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(nsName[0])));
    }
    std::filesystem::path root = std::filesystem::current_path() / compName;
    std::filesystem::create_directories(root / "src");
    std::ofstream(root / "Component.stride")
        << "componentManifest " << nsName << " {\n"
        << "    name: \"" << compName << "\"\n"
        << "    componentVersion: \"0.1.0\"\n"
        << "    kind: ComponentKind::Code\n"
        << "    namespace: \"" << nsName << "\"\n"
        << "    entry: \"src/" << nsName << ".stride\"\n"
        << "    exports: [\"" << nsName << "\"]\n"
        << "    strictExports: on\n"
        << "}\n";
    std::ofstream(root / "src" / (nsName + ".stride"))
        << "package " << nsName << "\n";
    std::cout << "Initialized Stride component '" << compName << "' in " << root.string() << "\n";
    return 0;
  }
  std::cerr << "Unknown component subcommand '" << sub << "'. Use list, check, or init.\n";
  return 1;
}

int handleSystemCommand(const std::vector<std::string> &args, const std::string &strideRoot) {
  if (args.empty() || args[0] == "list") {
    std::cout << "Available Systems in STRIDEROOT (" << strideRoot << "):\n";
    std::filesystem::path sysPath = std::filesystem::path(strideRoot) / "systems";
    if (!std::filesystem::exists(sysPath) || !std::filesystem::is_directory(sysPath)) {
      std::cerr << "Error: No 'systems' directory found in STRIDEROOT: " << strideRoot << "\n";
      return 1;
    }
    for (const auto &sysEntry : std::filesystem::directory_iterator{sysPath}) {
      if (sysEntry.is_directory()) {
        std::string sysName = sysEntry.path().filename().generic_string();
        std::vector<std::string> versions;
        for (const auto &verEntry : std::filesystem::directory_iterator{sysEntry.path()}) {
          if (verEntry.is_directory()) {
            versions.push_back(verEntry.path().filename().generic_string());
          }
        }
        std::cout << "  - " << sysName;
        if (!versions.empty()) {
          std::cout << " [versions: ";
          for (size_t i = 0; i < versions.size(); ++i) {
            std::cout << versions[i] << (i + 1 < versions.size() ? ", " : "");
          }
          std::cout << "]";
        }
        std::cout << "\n";
      }
    }
    return 0;
  }

  if (args[0] == "upgrade") {
    std::filesystem::path targetDir = std::filesystem::current_path();
    std::string targetVersion = "1.0";

    if (args.size() >= 2) {
      if (std::filesystem::is_directory(args[1])) {
        targetDir = args[1];
        if (args.size() >= 3) {
          targetVersion = args[2];
        }
      } else {
        targetVersion = args[1];
      }
    }

    std::cout << "Scanning folder '" << targetDir.string() << "' for Stride files to upgrade to version "
              << targetVersion << "...\n";

    std::regex useRegex(R"((\buse\s+[\w:]+\s+version\s+)([0-9]+\.[0-9]+))");
    int filesModified = 0;

    for (const auto &entry : std::filesystem::recursive_directory_iterator(targetDir)) {
      if (entry.is_regular_file() && entry.path().extension() == ".stride") {
        std::ifstream inFile(entry.path());
        if (!inFile) continue;
        std::string content((std::istreambuf_iterator<char>(inFile)), std::istreambuf_iterator<char>());
        inFile.close();

        std::string updated = std::regex_replace(content, useRegex, "$1" + targetVersion);
        if (updated != content) {
          std::ofstream outFile(entry.path(), std::ios::trunc);
          if (outFile) {
            outFile << updated;
            std::cout << "  Upgraded: " << entry.path().filename().string() << "\n";
            filesModified++;
          }
        }
      }
    }

    std::cout << "Upgrade completed. Modified " << filesModified << " file(s).\n";
    return 0;
  }

  std::cerr << "Unknown system subcommand: " << args[0] << "\n";
  return 1;
}

int handleToolCommand(const std::vector<std::string> &args, const std::string &strideRoot) {
  strd::ToolManager toolManager(strideRoot);

  if (args.empty() || args[0] == "list") {
    std::cout << "Stride Hardware & Tool Templates (" << strideRoot << "):\n";
    if (toolManager.toolTemplates.empty()) {
      std::cout << "  (No tool templates discovered in STRIDEROOT/tools)\n";
    }
    for (const auto &toolTemplate : toolManager.toolTemplates) {
      std::cout << "  - " << toolTemplate->strideName << " (" << toolTemplate->displayName << ")\n";
    }
    return 0;
  }

  if (args[0] == "generate") {
    std::cout << "Generating all local hardware and tool configurations...\n";
    toolManager.updateAllLocalConfigs();
    std::cout << "Local tool configuration updated successfully.\n";
    return 0;
  }

  std::cerr << "Unknown tool subcommand: " << args[0] << "\n";
  return 1;
}

int handleDoctorCommand(const std::string &strideRoot) {
  std::cout << "=== Stride Doctor Diagnostic Check ===\n\n";

  // 1. STRIDEROOT check
  std::cout << "[1/4] Checking STRIDEROOT...\n";
  if (strideRoot.empty()) {
    std::cout << "  [FAIL] STRIDEROOT is not set and could not be detected automatically.\n";
  } else {
    std::cout << "  [OK] STRIDEROOT: " << strideRoot << "\n";
    std::filesystem::path libPath = std::filesystem::path(strideRoot) / "library";
    std::filesystem::path sysPath = std::filesystem::path(strideRoot) / "systems";
    if (std::filesystem::exists(libPath)) {
      std::cout << "  [OK] Standard library folder found.\n";
    } else {
      std::cout << "  [WARN] Missing 'library/' directory in STRIDEROOT.\n";
    }
    if (std::filesystem::exists(sysPath)) {
      std::cout << "  [OK] Systems folder found.\n";
    } else {
      std::cout << "  [WARN] Missing 'systems/' directory in STRIDEROOT.\n";
    }
  }

  // 2. PATH check
  std::cout << "\n[2/4] Checking PATH environment...\n";
  const char *pathEnv = std::getenv("PATH");
  if (pathEnv) {
    std::cout << "  [OK] System PATH is accessible.\n";
  } else {
    std::cout << "  [FAIL] PATH environment variable is empty or unavailable.\n";
  }

  // 3. C++ Host Compiler Check
  std::cout << "\n[3/4] Checking Host C++ Compiler / Toolchain...\n";
#if defined(_WIN32)
  int clStatus = std::system("where cl >nul 2>&1");
  int clangStatus = std::system("where clang >nul 2>&1");
  if (clangStatus == 0) {
    std::cout << "  [OK] Clang LLVM compiler detected in PATH.\n";
  } else if (clStatus == 0) {
    std::cout << "  [OK] MSVC cl.exe compiler detected in PATH.\n";
  } else {
    std::cout << "  [WARN] Neither clang nor cl.exe detected in current PATH.\n";
  }
#else
  int clangStatus = std::system("which clang >/dev/null 2>&1");
  int gccStatus = std::system("which gcc >/dev/null 2>&1");
  if (clangStatus == 0) {
    std::cout << "  [OK] Clang detected in PATH.\n";
  } else if (gccStatus == 0) {
    std::cout << "  [OK] GCC detected in PATH.\n";
  } else {
    std::cout << "  [WARN] Neither clang nor gcc detected in PATH.\n";
  }
#endif

  // 4. VS Code Integration Check
  std::cout << "\n[4/4] Checking VS Code CLI...\n";
#if defined(_WIN32)
  int codeStatus = std::system("where code >nul 2>&1");
#else
  int codeStatus = std::system("which code >/dev/null 2>&1");
#endif
  if (codeStatus == 0) {
    std::cout << "  [OK] Visual Studio Code CLI ('code') is installed and in PATH.\n";
  } else {
    std::cout << "  [INFO] VS Code CLI ('code') not found in PATH.\n";
  }

  std::cout << "\nDoctor check completed.\n";
  return 0;
}

int handleSetupVscode(const std::string &strideRoot) {
  std::cout << "Setting up Stride VS Code Extension...\n";

  // Look for bundled VSIX in standard locations:
  std::vector<std::filesystem::path> vsixCandidates;
  if (!strideRoot.empty()) {
    vsixCandidates.push_back(std::filesystem::path(strideRoot).parent_path() / "vscode" / "stride-language.vsix");
    vsixCandidates.push_back(std::filesystem::path(strideRoot) / "vscode" / "stride-language.vsix");
  }
#if defined(_WIN32)
  const char *localApp = std::getenv("LOCALAPPDATA");
  if (localApp) {
    vsixCandidates.push_back(std::filesystem::path(localApp) / "Programs" / "Stride" / "vscode" / "stride-language.vsix");
  }
#endif

  std::filesystem::path foundVsix;
  for (const auto &cand : vsixCandidates) {
    if (std::filesystem::exists(cand)) {
      foundVsix = cand;
      break;
    }
  }

  std::string cmd;
  if (!foundVsix.empty()) {
    std::cout << "Found bundled extension: " << foundVsix.string() << "\n";
    cmd = "code --install-extension \"" + foundVsix.string() + "\" --force";
  } else {
    std::cout << "No local .vsix found. Attempting installation from marketplace...\n";
    cmd = "code --install-extension StrideLang.stride-language";
  }

  std::cout << "Executing: " << cmd << "\n";
  int res = std::system(cmd.c_str());
  if (res == 0) {
    std::cout << "[OK] Stride VS Code extension installed successfully!\n";
    return 0;
  } else {
    std::cerr << "[FAIL] Failed to install VS Code extension (exit code " << res << ").\n"
              << "Please ensure VS Code is installed and 'code' is available in your PATH.\n";
    return 1;
  }
}

} // namespace

#ifndef STRIDE_VERSION
#define STRIDE_VERSION "0.1.0"
#endif

int main(int argc, char *argv[]) {
  if (argc < 2) {
    printUsage(argv[0]);
    return 0;
  }

  std::string firstArg = argv[1];

  if (firstArg == "-h" || firstArg == "--help") {
    printUsage(argv[0]);
    return 0;
  }

  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();

  if (firstArg == "-v" || firstArg == "--version") {
    std::cout << "stride version " << STRIDE_VERSION << " (Stride Toolchain & Driver)\n"
              << "STRIDEROOT: " << (strideRoot.empty() ? "(none detected)" : strideRoot) << "\n";
    return 0;
  }

  // Subcommand dispatch
  if (firstArg == "build" || firstArg == "flash" || firstArg == "run") {
    std::vector<std::string> buildArgs;
    for (int i = 2; i < argc; ++i) {
      buildArgs.push_back(argv[i]);
    }
    return strd::runUnifiedCommand(buildArgs, strideRoot, firstArg);
  }

  if (firstArg == "devices") {
    std::vector<std::string> devArgs;
    for (int i = 2; i < argc; ++i) {
      devArgs.push_back(argv[i]);
    }
    return strd::runDevicesCommand(devArgs, strideRoot);
  }

  if (firstArg == "debug-config") {
    std::vector<std::string> dbgArgs;
    for (int i = 2; i < argc; ++i) {
      dbgArgs.push_back(argv[i]);
    }
    return strd::runDebugConfigCommand(dbgArgs, strideRoot);
  }

  if (firstArg == "compile") {
    std::vector<std::string> compileArgs;
    for (int i = 2; i < argc; ++i) {
      compileArgs.push_back(argv[i]);
    }
    return strd::runStridec(compileArgs);
  }

  if (firstArg == "system") {
    std::vector<std::string> sysArgs;
    for (int i = 2; i < argc; ++i) {
      sysArgs.push_back(argv[i]);
    }
    return handleSystemCommand(sysArgs, strideRoot);
  }

  if (firstArg == "tool") {
    std::vector<std::string> toolArgs;
    for (int i = 2; i < argc; ++i) {
      toolArgs.push_back(argv[i]);
    }
    return handleToolCommand(toolArgs, strideRoot);
  }

  if (firstArg == "component") {
    std::vector<std::string> compArgs;
    for (int i = 2; i < argc; ++i) {
      compArgs.push_back(argv[i]);
    }
    return handleComponentCommand(compArgs, strideRoot);
  }

  if (firstArg == "env") {
    std::vector<std::string> envArgs;
    for (int i = 2; i < argc; ++i) {
      envArgs.push_back(argv[i]);
    }
    return handleEnvCommand(envArgs, strideRoot);
  }

  if (firstArg == "doctor") {
    return handleDoctorCommand(strideRoot);
  }

  if (firstArg == "setup") {
    if (argc >= 3 && std::string(argv[2]) == "vscode") {
      return handleSetupVscode(strideRoot);
    }
    std::cerr << "Unknown setup target. Use 'stride setup vscode'.\n";
    return 1;
  }

  // Direct compilation shorthand: e.g. 'stride test.stride -o test.o' or compiler flags
  if (firstArg.size() >= 7 && firstArg.substr(firstArg.size() - 7) == ".stride") {
    std::vector<std::string> compileArgs;
    for (int i = 1; i < argc; ++i) {
      compileArgs.push_back(argv[i]);
    }
    return strd::runStridec(compileArgs);
  }

  if (!firstArg.empty() && firstArg[0] == '-') {
    std::vector<std::string> compileArgs;
    for (int i = 1; i < argc; ++i) {
      compileArgs.push_back(argv[i]);
    }
    return strd::runStridec(compileArgs);
  }

  std::cerr << "Unknown stride command: '" << firstArg << "'. Run 'stride --help' for available commands.\n";
  return 1;
}
