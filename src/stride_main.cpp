/*
    Stride is licensed under the terms of the 3-clause BSD license.

    Copyright (C) 2017-2026. The Regents of the University of California.
    All rights reserved.

    Unified Stride CLI Toolchain Front-end ('stride').
*/

#include "stridec/driver.hpp"
#include "stridec/board_builder.hpp"
#include "stride/stridegen/componentindex.hpp"
#include "stride/stridegen/componentintegrity.hpp"
#include "stride/stridegen/componentmanifest.hpp"
#include "stride/stridegen/componentregistry.hpp"
#include "stride/stridegen/stridesystem.hpp"
#include "stride/stridegen/toolmanager.hpp"
#include "stride/utils/astfunctions.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>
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
      << "  check-registers [<Device>...] Compare devices' clock register fields with the vendor's SVD/ATDF\n"
      << "  devicegen [--check] [<src>...] Write device files from their sources and the vendor's SVD/ATDF\n"
      << "  system list                   List systems and platforms available in STRIDEROOT\n"
      << "  system upgrade [dir] [ver]    Upgrade 'use <System> version' in files within a folder\n"
      << "  component <subcommand>        Manage external Stride components (list, search, install, add, uninstall, outdated, pin, prune, update, check, init, pack, verify)\n"
      << "  tool <subcommand>             Manage toolchains & SDK paths (list, set, use, unset, verify, install, import, path, generate)\n"
      << "  python <subcommand>           Manage Python environments (list, init, set, verify)\n"
      << "  env <subcommand>              Manage virtual Stride environments (create, activate, deactivate, status, run)\n"
      << "  doctor [SystemName]           Verify environment, STRIDEROOT, tools, and dependencies\n"
      << "  setup vscode                  Install or update the bundled Stride VS Code extension\n\n"
      << "Options:\n"
      << "  -h, --help                    Show this help message\n"
      << "  -v, --version                 Display version and active STRIDEROOT\n\n"
      << "Run '" << prog << " compile --help', '" << prog << " build --help' or '" << prog
      << " flash --help' for command-specific options.\n";
}

int executeExecutionContext(const strd::ExecutionContext &ctx) {
  auto setEnvVar = [](const std::string &k, const std::string &v) {
#if defined(_WIN32)
    _putenv_s(k.c_str(), v.c_str());
#else
    setenv(k.c_str(), v.c_str(), 1);
#endif
  };

  for (const auto &[k, v] : ctx.envVars) {
    setEnvVar(k, v);
  }

  if (!ctx.prependPathDirs.empty()) {
#if defined(_WIN32)
    const char sep = ';';
#else
    const char sep = ':';
#endif
    std::string newPath;
    for (const auto &d : ctx.prependPathDirs) {
      if (!newPath.empty()) newPath.push_back(sep);
      newPath += d;
    }
    if (const char *oldPath = std::getenv("PATH"); oldPath && *oldPath) {
      if (!newPath.empty()) newPath.push_back(sep);
      newPath += oldPath;
    }
    setEnvVar("PATH", newPath);
  }

  auto quoteArg = [](const std::string &s) -> std::string {
    if (s.find(' ') == std::string::npos && s.find('\t') == std::string::npos) {
      return s;
    }
    return "\"" + s + "\"";
  };

  std::ostringstream cmd;
  if (ctx.executable == "cmd.exe" && ctx.arguments.size() == 2 && ctx.arguments[0] == "/c") {
    cmd << "cmd.exe /c \"" << ctx.arguments[1] << "\"";
  } else if (ctx.executable == "/bin/sh" && ctx.arguments.size() == 2 && ctx.arguments[0] == "-c") {
    cmd << "/bin/sh -c \"" << ctx.arguments[1] << "\"";
  } else {
    cmd << quoteArg(ctx.executable);
    for (const auto &a : ctx.arguments) {
      cmd << " " << quoteArg(a);
    }
  }

  std::error_code ec;
  std::filesystem::path prevCwd;
  bool changedDir = false;
  if (!ctx.workingDirectory.empty()) {
    prevCwd = std::filesystem::current_path(ec);
    std::filesystem::current_path(ctx.workingDirectory, ec);
    changedDir = !ec;
  }
  int rc = std::system(cmd.str().c_str());
  if (changedDir) {
    std::filesystem::current_path(prevCwd, ec);
  }
  return rc;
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

  if (sub == "run") {
    std::string pythonProfile;
    std::string toolName;
    std::vector<std::string> withPackages;
    std::vector<std::string> cmdAndArgs;
    bool afterDashDash = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (afterDashDash) {
        cmdAndArgs.push_back(args[i]);
      } else if (args[i] == "--") {
        afterDashDash = true;
      } else if (args[i] == "--python" && i + 1 < args.size()) {
        pythonProfile = args[++i];
      } else if (args[i] == "--tool" && i + 1 < args.size()) {
        toolName = args[++i];
      } else if (args[i] == "--with" && i + 1 < args.size()) {
        withPackages.push_back(args[++i]);
      } else {
        cmdAndArgs.push_back(args[i]);
        afterDashDash = true;
      }
    }
    if (cmdAndArgs.empty() && toolName.empty()) {
      std::cerr << "Usage: stride env run [--python <profile>] [--tool <name>] [--with <pkg>] -- <cmd> [args...]\n";
      return 1;
    }
    strd::ToolManager tm(strideRoot);
    strd::ExecutionContext ctx;
    if (!toolName.empty()) {
      std::vector<std::string> toolArgs;
      if (!cmdAndArgs.empty()) {
        toolArgs = cmdAndArgs;
      }
      ctx = tm.prepareToolExecution(toolName, toolArgs);
    } else {
      std::string cmd = cmdAndArgs[0];
      std::vector<std::string> cmdArgs(cmdAndArgs.begin() + 1, cmdAndArgs.end());
      ctx = tm.preparePythonExecution(pythonProfile, cmd, cmdArgs, withPackages);
    }
    return executeExecutionContext(ctx);
  }

  std::cerr << "Unknown env subcommand '" << sub
            << "'. Use create, activate, deactivate, status, or run.\n";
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
    std::filesystem::path dir = args.size() >= 2 ? std::filesystem::path(args[1]) : std::filesystem::current_path();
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
    std::filesystem::path dir = args.size() >= 2 ? std::filesystem::path(args[1]) : std::filesystem::current_path();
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
    std::filesystem::path dir = args.size() >= 2 ? std::filesystem::path(args[1]) : std::filesystem::current_path();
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
  if (sub == "search") {
    std::string query = args.size() >= 2 ? args[1] : "";
    strd::ComponentIndex idx;
    idx.loadDefault(strideRoot);
    auto matches = idx.search(query);
    std::cout << "Stride Component Index"
              << (query.empty() ? "" : (" (query: \"" + query + "\")")) << ":\n";
    if (matches.empty()) {
      std::cout << "  (No matching components found)\n";
      return 0;
    }
    for (const auto &e : matches) {
      std::cout << "  - " << e.name << " (" << e.version << ") ["
                << strd::componentKindName(e.kind) << "]";
      if (!e.lifecycle.support.empty()) {
        std::cout << " [" << e.lifecycle.support << "]";
      }
      std::cout << "\n";
      if (!e.description.empty()) {
        std::cout << "      " << e.description << "\n";
      }
      if (!e.provides.systems.empty() || !e.provides.frameworks.empty()) {
        std::cout << "      provides:";
        for (const auto &s : e.provides.systems) std::cout << " system:" << s;
        for (const auto &fw : e.provides.frameworks) std::cout << " framework:" << fw;
        for (const auto &p : e.provides.platforms) std::cout << " platform:" << p;
        std::cout << "\n";
      }
    }
    return 0;
  }
  if (sub == "outdated") {
    strd::ComponentRegistry reg;
    strd::ComponentDiscoveryOptions opts;
    opts.strideRoot = strideRoot;
    reg.discover(opts);
    strd::ComponentIndex idx;
    idx.loadDefault(strideRoot);
    int count = 0;
    for (const auto &c : reg.allComponents()) {
      auto latest = idx.find(c.name);
      if (latest && strd::compareVersions(latest->version, c.version) > 0) {
        ++count;
        std::cout << "  - " << c.name << ": installed " << c.version
                  << " -> available " << latest->version << "\n";
      }
    }
    if (count == 0) {
      std::cout << "All installed components are up to date.\n";
    }
    return 0;
  }
  if (sub == "pin") {
    if (args.size() < 3) {
      std::cerr << "Usage: stride component pin <name> <version>\n";
      return 1;
    }
    std::string envDir;
    if (const char *activeEnv = std::getenv("STRIDE_ENV"); activeEnv && *activeEnv) {
      envDir = activeEnv;
    } else {
      envDir = strd::ComponentRegistry::findLocalEnvironmentDir({});
    }
    std::filesystem::path lockPath =
        envDir.empty() ? (std::filesystem::current_path() / "Component.lock.stride")
                       : (std::filesystem::path(envDir) / "Component.lock.stride");
    strd::ComponentLockfile lock;
    std::string err;
    lock.load(lockPath.generic_string(), err);
    lock.setPinned(args[1], args[2], true);
    if (!lock.save(lockPath.generic_string(), err)) {
      std::cerr << "stride component pin: error: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Pinned " << args[1] << " to " << args[2] << " in " << lockPath.string() << "\n";
    return 0;
  }
  if (sub == "prune") {
    std::string envDir;
    if (const char *activeEnv = std::getenv("STRIDE_ENV"); activeEnv && *activeEnv) {
      envDir = activeEnv;
    } else {
      envDir = strd::ComponentRegistry::findLocalEnvironmentDir({});
    }
    std::error_code ec;
    int removed = 0;
    if (!envDir.empty()) {
      std::filesystem::path cacheDir = std::filesystem::path(envDir) / ".strdcache";
      if (std::filesystem::exists(cacheDir, ec)) {
        for (const auto &entry : std::filesystem::directory_iterator(cacheDir, ec)) {
          std::filesystem::remove_all(entry.path(), ec);
          ++removed;
        }
      }
    }
    std::filesystem::path compBase =
        envDir.empty() ? std::filesystem::path(strd::ComponentRegistry::defaultUserComponentsDir())
                       : (std::filesystem::path(envDir) / "components");
    if (std::filesystem::exists(compBase, ec)) {
      for (const auto &nameDir : std::filesystem::directory_iterator(compBase, ec)) {
        if (!nameDir.is_directory(ec)) continue;
        std::vector<std::filesystem::path> versions;
        for (const auto &verDir : std::filesystem::directory_iterator(nameDir.path(), ec)) {
          if (verDir.is_directory(ec)) versions.push_back(verDir.path());
        }
        if (versions.size() > 1) {
          std::sort(versions.begin(), versions.end(),
                    [](const auto &a, const auto &b) {
                      return strd::compareVersions(a.filename().string(),
                                                   b.filename().string()) > 0;
                    });
          for (size_t i = 1; i < versions.size(); ++i) {
            std::filesystem::remove_all(versions[i], ec);
            ++removed;
          }
        }
      }
    }
    std::cout << "[OK] Pruned " << removed << " stale cache/version entry(ies).\n";
    return 0;
  }
  if (sub == "install" || sub == "add" || sub == "update") {
    if (sub == "update" && args.size() < 2) {
      strd::ComponentRegistry reg;
      strd::ComponentDiscoveryOptions opts;
      opts.strideRoot = strideRoot;
      reg.discover(opts);
      strd::ComponentIndex idx;
      idx.loadDefault(strideRoot);
      int updated = 0;
      for (const auto &c : reg.allComponents()) {
        auto latest = idx.find(c.name);
        if (latest && strd::compareVersions(latest->version, c.version) > 0) {
          std::vector<std::string> subArgs = {"install", c.name + "@" + latest->version};
          if (handleComponentCommand(subArgs, strideRoot) == 0) {
            ++updated;
          }
        }
      }
      if (updated == 0) {
        std::cout << "All installed components are already at the latest indexed version.\n";
      }
      return 0;
    }
    if (args.size() < 2) {
      std::cerr << "Usage: stride component " << sub
                << " <dir|archive.stridecomp|git-url|name[@version]> [--global] [--env <dir>] [--verify-sig] [--no-sdks]\n";
      return 1;
    }
    std::string inputSpec = args[1];
    std::filesystem::path inputPath(inputSpec);
    bool globalInstall = false;
    bool verifySig = false;
    bool provisionSdks = true;
    std::string envDir;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--global") globalInstall = true;
      else if (args[i] == "--verify-sig") verifySig = true;
      else if (args[i] == "--no-sdks") provisionSdks = false;
      else if (args[i] == "--env" && i + 1 < args.size()) envDir = args[++i];
    }

    // If neither --env nor --global was given, honor active STRIDE_ENV or local .stride_env.
    if (envDir.empty() && !globalInstall) {
      if (const char *activeEnv = std::getenv("STRIDE_ENV"); activeEnv && *activeEnv) {
        envDir = activeEnv;
      } else {
        envDir = strd::ComponentRegistry::findLocalEnvironmentDir({});
      }
    }

    std::error_code ec;
    std::filesystem::path srcDir = inputPath;
    std::filesystem::path tempExtractDir;
    std::string fetchedGitUrl;
    std::string fetchedGitRef;

    auto isRemoteUrl = [](const std::string &s) {
      return s.rfind("https://", 0) == 0 || s.rfind("http://", 0) == 0 ||
             s.rfind("git@", 0) == 0 || s.rfind("ssh://", 0) == 0;
    };

    if (std::filesystem::is_regular_file(inputPath, ec)) {
      tempExtractDir = std::filesystem::temp_directory_path(ec) /
                       ("stride_extract_" + std::to_string(std::hash<std::string>{}(inputPath.generic_string())));
      std::filesystem::remove_all(tempExtractDir, ec);
      std::filesystem::create_directories(tempExtractDir, ec);
      std::string extractCmd = "cmake -E tar xzf \"" + inputPath.generic_string() + "\"";
      auto prevCwd = std::filesystem::current_path(ec);
      std::filesystem::current_path(tempExtractDir, ec);
      int rc = std::system(extractCmd.c_str());
      std::filesystem::current_path(prevCwd, ec);
      if (rc != 0) {
        std::filesystem::remove_all(tempExtractDir, ec);
        std::cerr << "stride component install: failed to extract archive " << inputPath.string() << "\n";
        return 1;
      }
      if (std::filesystem::exists(tempExtractDir / "Component.stride", ec)) {
        srcDir = tempExtractDir;
      } else {
        for (const auto &entry : std::filesystem::directory_iterator(tempExtractDir, ec)) {
          if (entry.is_directory(ec) &&
              std::filesystem::exists(entry.path() / "Component.stride", ec)) {
            srcDir = entry.path();
            break;
          }
        }
      }
    } else if (!std::filesystem::exists(inputPath, ec)) {
      // Remote URL or Index.stride catalog lookup via ProviderRegistry
      strd::RequirementSpec fetchSpec;
      fetchSpec.kind = strd::RequirementKind::Component;
      std::string providerKind = "git";

      if (isRemoteUrl(inputSpec)) {
        fetchSpec.name = "remote_component";
        if (inputSpec.size() >= 11 &&
            inputSpec.substr(inputSpec.size() - 11) == ".stridecomp") {
          providerKind = "archive";
          fetchSpec.archiveUrl = inputSpec;
        } else {
          fetchSpec.gitUrl = inputSpec;
          fetchedGitUrl = inputSpec;
        }
      } else {
        std::string idxName = inputSpec;
        std::string idxVer;
        if (auto at = inputSpec.find('@'); at != std::string::npos) {
          idxName = inputSpec.substr(0, at);
          idxVer = inputSpec.substr(at + 1);
        }
        strd::ComponentIndex idx;
        idx.loadDefault(strideRoot);
        auto entry = idx.find(idxName, idxVer);
        if (!entry) {
          std::cerr << "stride component install: '" << inputSpec
                    << "' not found locally or in Component Index (Index.stride).\n";
          return 1;
        }
        fetchSpec.name = entry->name;
        fetchSpec.version = entry->version;
        if (!entry->archiveUrl.empty()) {
          providerKind = "archive";
          fetchSpec.archiveUrl = entry->archiveUrl;
          fetchSpec.sha256 = entry->sha256;
        } else {
          providerKind = "git";
          fetchSpec.gitUrl = entry->gitUrl;
          fetchSpec.gitRef = entry->gitTag;
          fetchedGitUrl = entry->gitUrl;
          fetchedGitRef = entry->gitTag;
        }
      }

      strd::ProviderRegistry preg;
      preg.loadFromStrideRoot(strideRoot);
      auto provider = preg.selectProvider(providerKind);
      if (!provider) {
        std::cerr << "stride component install: no '" << providerKind
                  << "' provider available on this host.\n";
        return 1;
      }
      tempExtractDir = std::filesystem::temp_directory_path(ec) /
                       ("stride_fetch_" + std::to_string(std::hash<std::string>{}(inputSpec)));
      std::filesystem::remove_all(tempExtractDir, ec);
      std::string fetchErr;
      std::cout << "Fetching component via " << provider->providerId() << "...\n";
      if (!provider->provision(fetchSpec, tempExtractDir.generic_string(), fetchErr)) {
        std::filesystem::remove_all(tempExtractDir, ec);
        std::cerr << "stride component install: fetch failed: " << fetchErr << "\n";
        return 1;
      }
      srcDir = tempExtractDir;
      if (!std::filesystem::exists(srcDir / "Component.stride", ec)) {
        for (const auto &entry : std::filesystem::directory_iterator(tempExtractDir, ec)) {
          if (entry.is_directory(ec) &&
              std::filesystem::exists(entry.path() / "Component.stride", ec)) {
            srcDir = entry.path();
            break;
          }
        }
      }
    }

    auto cleanupTemp = [&]() {
      if (!tempExtractDir.empty()) {
        std::error_code rmEc;
        std::filesystem::remove_all(tempExtractDir, rmEc);
      }
    };

    strd::ComponentManifest m;
    std::string err;
    if (!strd::parseComponentManifest((srcDir / "Component.stride").generic_string(), m, err)) {
      cleanupTemp();
      std::cerr << "stride component install: error: " << err << "\n";
      return 1;
    }
    if (std::filesystem::exists(srcDir / "checksums.sha256") &&
        !strd::verifyComponentChecksums(srcDir.generic_string(), err)) {
      cleanupTemp();
      std::cerr << "stride component install: error: " << err << "\n";
      return 1;
    }
    if (!strd::verifyComponentSignature(srcDir.generic_string(), "", verifySig, err)) {
      cleanupTemp();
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
    std::filesystem::remove_all(dest, ec);
    std::filesystem::create_directories(dest.parent_path(), ec);
    std::filesystem::copy(srcDir, dest, std::filesystem::copy_options::recursive, ec);
    cleanupTemp();
    if (ec) {
      std::cerr << "stride component install: copy failed: " << ec.message() << "\n";
      return 1;
    }
    std::cout << "[OK] Installed " << m.name << " (" << m.version << ") ["
              << strd::componentKindName(m.kind) << "] to " << dest.string() << "\n";

    // Update Component.lock.stride if inside an environment or lockfile exists in cwd
    {
      std::filesystem::path lockPath;
      if (!envDir.empty()) {
        lockPath = std::filesystem::path(envDir) / "Component.lock.stride";
      } else if (std::filesystem::exists(std::filesystem::current_path() / "Component.lock.stride", ec)) {
        lockPath = std::filesystem::current_path() / "Component.lock.stride";
      }
      if (!lockPath.empty()) {
        strd::ComponentLockfile lock;
        std::string lockErr;
        lock.load(lockPath.generic_string(), lockErr);
        strd::ComponentLockEntry le;
        le.name = m.name;
        le.version = m.version;
        le.gitUrl = fetchedGitUrl;
        le.commit = fetchedGitRef;
        strd::sha256File((dest / "Component.stride").generic_string(), le.manifestSha256, lockErr);
        lock.upsert(le);
        if (lock.save(lockPath.generic_string(), lockErr)) {
          std::cout << "  Updated lockfile: " << lockPath.string() << "\n";
        }
      }
    }

    // Provision declared externalSdks via ProviderRegistry & register path tokens in ToolManager
    if (provisionSdks && !m.externalSdks.empty()) {
      strd::ToolManager tm(strideRoot);
      for (const auto &sdk : m.externalSdks) {
        std::string token = sdk.outputPathToken.empty() ? sdk.name : sdk.outputPathToken;
        if (!tm.findPath(token).empty()) {
          std::cout << "  [OK] External SDK '" << sdk.name << "' already configured ("
                    << tm.findPath(token) << ")\n";
          continue;
        }
        std::string kind = sdk.provider.empty() ? "git" : sdk.provider;
        auto provider = tm.providerRegistry().selectProvider(kind);
        if (!provider) {
          std::cerr << "  [WARN] External SDK '" << sdk.name
                    << "' requires provider '" << kind
                    << "' which is not available. Configure manually with: stride tool set "
                    << token << " <path>\n";
          continue;
        }
        std::filesystem::path sdkDest =
            std::filesystem::path(tm.effectiveUserStrideDir()) / "sdks" / sdk.name /
            (sdk.version.empty() ? "latest" : sdk.version);
        strd::RequirementSpec spec;
        spec.kind = strd::RequirementKind::ExternalSdk;
        spec.name = sdk.name;
        spec.version = sdk.version;
        spec.gitUrl = sdk.gitUrl;
        spec.gitRef = !sdk.commit.empty() ? sdk.commit : sdk.tag;
        spec.archiveUrl = sdk.archiveUrl;
        spec.sha256 = sdk.sha256;
        spec.sparsePaths = sdk.sparsePaths;
        std::string sdkErr;
        if (!std::filesystem::exists(sdkDest, ec)) {
          std::cout << "  Provisioning external SDK '" << sdk.name << "' via "
                    << provider->providerId() << " -> " << sdkDest.string() << "...\n";
          if (!provider->provision(spec, sdkDest.generic_string(), sdkErr)) {
            std::cerr << "  [WARN] Failed to provision external SDK '" << sdk.name
                      << "': " << sdkErr << "\n";
            continue;
          }
        }
        strd::PathInstallation pi;
        pi.name = token;
        pi.path = sdkDest.generic_string();
        pi.sdkVersion = sdk.version;
        pi.source = "managed";
        pi.active = true;
        tm.setManualPath(pi, !envDir.empty(), sdkErr);
        std::cout << "  [OK] Registered external SDK path '" << token << "' -> "
                  << sdkDest.string() << "\n";
      }
    }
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
    if (envDir.empty() && !globalInstall) {
      if (const char *activeEnv = std::getenv("STRIDE_ENV"); activeEnv && *activeEnv) {
        envDir = activeEnv;
      } else {
        envDir = strd::ComponentRegistry::findLocalEnvironmentDir({});
      }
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
  std::string sub = args.empty() ? "list" : args[0];

  if (sub == "list") {
    std::cout << "Stride Tools & SDK Paths (" << strideRoot << "):\n";
    std::cout << "  Tools:\n";
    if (toolManager.toolTemplates.empty() && toolManager.toolInstallations.empty()) {
      std::cout << "    (None)\n";
    }
    std::set<std::string> listedTools;
    for (const auto &tpl : toolManager.toolTemplates) {
      listedTools.insert(tpl->output);
      const auto *inst = toolManager.findToolInstallation(tpl->output);
      std::string tag = "[AVAILABLE]";
      if (inst && !inst->executable.empty()) {
        tag = "[CONFIGURED (" + inst->source + ")]";
      } else if (toolManager.manualProvisions.count(tpl->strideName)) {
        tag = "[PROPRIETARY / MANUAL]";
      }
      std::cout << "    - " << tpl->output << " (" << tpl->displayName << ") " << tag;
      if (inst && !inst->executable.empty()) {
        std::cout << " -> " << inst->executable;
        if (!inst->toolVersion.empty()) std::cout << " (v" << inst->toolVersion << ")";
      }
      std::cout << "\n";
    }
    for (const auto &inst : toolManager.toolInstallations) {
      if (listedTools.count(inst.name)) continue;
      std::cout << "    - " << inst.name << " [CONFIGURED (" << inst.source << ")] -> "
                << inst.executable;
      if (!inst.toolVersion.empty()) std::cout << " (v" << inst.toolVersion << ")";
      if (!inst.active) std::cout << " [inactive]";
      std::cout << "\n";
    }

    std::cout << "  SDK / Resource Paths:\n";
    if (toolManager.pathTemplates.empty() && toolManager.pathInstallations.empty()) {
      std::cout << "    (None)\n";
    }
    std::set<std::string> listedPaths;
    for (const auto &tpl : toolManager.pathTemplates) {
      listedPaths.insert(tpl->output);
      const auto *inst = toolManager.findPathInstallation(tpl->output);
      std::string tag = "[AVAILABLE]";
      if (inst && !inst->path.empty()) {
        tag = "[CONFIGURED (" + inst->source + ")]";
      } else if (toolManager.manualProvisions.count(tpl->strideName)) {
        tag = "[PROPRIETARY / MANUAL]";
      }
      std::cout << "    - " << tpl->output << " (" << tpl->displayName << ") " << tag;
      if (inst && !inst->path.empty()) {
        std::cout << " -> " << inst->path;
        if (!inst->sdkVersion.empty()) std::cout << " (v" << inst->sdkVersion << ")";
      }
      std::cout << "\n";
    }
    for (const auto &inst : toolManager.pathInstallations) {
      if (listedPaths.count(inst.name)) continue;
      std::cout << "    - " << inst.name << " [CONFIGURED (" << inst.source << ")] -> "
                << inst.path;
      if (!inst.sdkVersion.empty()) std::cout << " (v" << inst.sdkVersion << ")";
      if (!inst.active) std::cout << " [inactive]";
      std::cout << "\n";
    }
    return 0;
  }

  if (sub == "generate") {
    bool force = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--force") force = true;
    }
    std::cout << "Scanning and updating local tool configurations"
              << (force ? " (force overwrite)" : " (preserving manual entries)")
              << "...\n";
    toolManager.updateAllLocalConfigs(force);
    std::cout << "Updated: " << toolManager.userInstallationsFile() << "\n";
    return 0;
  }

  if (sub == "set") {
    if (args.size() < 3) {
      std::cerr << "Usage: stride tool set <Name> <PathOrExe> [--tool-version <ver>] "
                   "[--env KEY=VAL] [--prepend-path <dir>] [--env-script <script>] [--path] [--project]\n";
      return 1;
    }
    std::string name = args[1];
    std::string targetPath = args[2];
    std::string ver;
    std::map<std::string, std::string> envVars;
    std::vector<std::string> prependPath;
    std::string envScript;
    bool forcePath = false;
    bool projectScope = false;

    for (size_t i = 3; i < args.size(); ++i) {
      if (args[i] == "--project") projectScope = true;
      else if (args[i] == "--path") forcePath = true;
      else if ((args[i] == "--tool-version" || args[i] == "--version") && i + 1 < args.size()) {
        ver = args[++i];
      } else if (args[i] == "--env-script" && i + 1 < args.size()) {
        envScript = args[++i];
      } else if (args[i] == "--prepend-path" && i + 1 < args.size()) {
        prependPath.push_back(args[++i]);
      } else if (args[i] == "--env" && i + 1 < args.size()) {
        std::string kv = args[++i];
        if (auto eq = kv.find('='); eq != std::string::npos && eq > 0) {
          envVars[kv.substr(0, eq)] = kv.substr(eq + 1);
        }
      }
    }

    // Decide whether this is a pathTemplate or toolTemplate
    std::string matchedPathTpl;
    std::string matchedToolTpl;
    for (const auto &pt : toolManager.pathTemplates) {
      if (pt->output == name || pt->strideName == name) {
        matchedPathTpl = pt->strideName;
        name = pt->output;
        break;
      }
    }
    for (const auto &tt : toolManager.toolTemplates) {
      if (tt->output == name || tt->strideName == name) {
        matchedToolTpl = tt->strideName;
        name = tt->output;
        break;
      }
    }

    std::error_code ec;
    bool isPath = forcePath || !matchedPathTpl.empty() ||
                  (matchedToolTpl.empty() && std::filesystem::is_directory(targetPath, ec));

    std::string err;
    bool ok = false;
    if (isPath) {
      strd::PathInstallation inst;
      inst.name = name;
      inst.pathTemplate = matchedPathTpl;
      inst.path = targetPath;
      inst.sdkVersion = ver;
      inst.source = "manual";
      inst.envVars = envVars;
      inst.envScript = envScript;
      inst.active = true;
      ok = toolManager.setManualPath(inst, projectScope, err);
    } else {
      strd::ToolInstallation inst;
      inst.name = name;
      inst.toolTemplate = matchedToolTpl;
      inst.executable = targetPath;
      inst.toolVersion = ver;
      inst.source = "manual";
      inst.prependPath = prependPath;
      inst.envVars = envVars;
      inst.envScript = envScript;
      inst.active = true;
      ok = toolManager.setManualTool(inst, projectScope, err);
    }
    if (!ok) {
      std::cerr << "stride tool set: error: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Registered " << (isPath ? "path" : "tool") << " '" << name
              << "' -> " << targetPath << (projectScope ? " (project scope)" : " (user scope)") << "\n";
    auto vr = toolManager.verifyEntry(name);
    if (!vr.ok) {
      std::cerr << "  [WARN] Verification reported missing files:";
      for (const auto &mf : vr.missingFiles) std::cerr << " " << mf;
      std::cerr << "\n";
    }
    return 0;
  }

  if (sub == "use") {
    if (args.size() < 3) {
      std::cerr << "Usage: stride tool use <Name> <Version> [--project]\n";
      return 1;
    }
    bool projectScope = false;
    for (size_t i = 3; i < args.size(); ++i) {
      if (args[i] == "--project") projectScope = true;
    }
    std::string err;
    if (!toolManager.setActiveVersion(args[1], args[2], projectScope, err)) {
      std::cerr << "stride tool use: error: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Active version for '" << args[1] << "' set to '" << args[2] << "'\n";
    return 0;
  }

  if (sub == "unset") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride tool unset <Name> [--project]\n";
      return 1;
    }
    bool projectScope = false;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--project") projectScope = true;
    }
    std::string err;
    if (!toolManager.unsetEntry(args[1], projectScope, err)) {
      std::cerr << "stride tool unset: error: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Removed '" << args[1] << "'\n";
    return 0;
  }

  if (sub == "verify") {
    std::vector<strd::ToolVerificationResult> results;
    if (args.size() >= 2) {
      results.push_back(toolManager.verifyEntry(args[1]));
    } else {
      results = toolManager.verifyAll();
    }
    int failures = 0;
    for (const auto &r : results) {
      if (r.ok) {
        std::cout << "  [OK] " << r.name << " (" << r.source << ") -> " << r.resolvedPath << "\n";
      } else {
        ++failures;
        std::cout << "  [FAIL] " << r.name;
        if (r.resolvedPath.empty()) {
          std::cout << " (not configured)";
        } else {
          std::cout << " -> " << r.resolvedPath << " (missing:";
          for (const auto &mf : r.missingFiles) std::cout << " " << mf;
          std::cout << ")";
        }
        std::cout << "\n";
        if (!r.hint.empty()) {
          std::cout << "         Hint: " << r.hint << "\n";
        }
      }
    }
    return failures == 0 ? 0 : 1;
  }

  if (sub == "install") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride tool install <Name> [--project]\n";
      return 1;
    }
    bool projectScope = false;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--project") projectScope = true;
    }
    std::string err;
    if (!toolManager.installFromTemplate(args[1], projectScope, err)) {
      std::cerr << "stride tool install: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Installed '" << args[1] << "'\n";
    return 0;
  }

  if (sub == "import") {
    if (args.size() < 3) {
      std::cerr << "Usage: stride tool import <Name> <ArchivePath> [--path] [--project]\n";
      return 1;
    }
    bool asPath = false;
    bool projectScope = false;
    for (size_t i = 3; i < args.size(); ++i) {
      if (args[i] == "--path") asPath = true;
      else if (args[i] == "--project") projectScope = true;
    }
    for (const auto &pt : toolManager.pathTemplates) {
      if (pt->output == args[1] || pt->strideName == args[1]) {
        asPath = true;
        break;
      }
    }
    std::string err;
    if (!toolManager.importLocalArchive(args[1], args[2], asPath, projectScope, err)) {
      std::cerr << "stride tool import: error: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Imported '" << args[1] << "' from " << args[2] << "\n";
    return 0;
  }

  if (sub == "path") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride tool path <Name>\n";
      return 1;
    }
    std::string p = toolManager.findPath(args[1]);
    if (p.empty()) {
      p = toolManager.findTool(args[1]);
    }
    if (p.empty()) {
      std::cerr << "stride tool path: '" << args[1] << "' is not configured\n";
      return 1;
    }
    std::cout << p << "\n";
    return 0;
  }

  std::cerr << "Unknown tool subcommand: " << sub
            << ". Use list, set, use, unset, verify, install, import, path, or generate.\n";
  return 1;
}

int handlePythonCommand(const std::vector<std::string> &args, const std::string &strideRoot) {
  strd::ToolManager tm(strideRoot);
  std::string sub = args.empty() ? "list" : args[0];

  if (sub == "list") {
    std::cout << "Configured Python Environments:\n";
    if (tm.pythonInstallations.empty()) {
      std::cout << "  (None configured — run 'stride python init' or 'stride python set <path>')\n";
    }
    for (const auto &py : tm.pythonInstallations) {
      std::cout << "  - " << py.name << (py.isDefault ? " [default]" : "")
                << " (" << py.provider << ", " << py.source << ") -> "
                << (!py.executable.empty() ? py.executable : py.envRoot) << "\n";
    }
    std::cout << "Available Python Providers:\n";
    for (const auto &p : tm.providerRegistry().providers()) {
      if (p->kind() != "python") continue;
      std::cout << "  - " << p->providerId() << " (priority " << p->priority() << ") "
                << (p->isAvailableOnHost() ? "[AVAILABLE]" : "[not found]") << "\n";
    }
    return 0;
  }

  if (sub == "init") {
    std::string profileName = "Default";
    std::string preferredProvider;
    std::vector<std::string> packages;
    bool projectScope = false;
    for (size_t i = 1; i < args.size(); ++i) {
      if (args[i] == "--project") projectScope = true;
      else if (args[i] == "--provider" && i + 1 < args.size()) preferredProvider = args[++i];
      else if (args[i] == "--with" && i + 1 < args.size()) packages.push_back(args[++i]);
      else if (!args[i].empty() && args[i][0] != '-') profileName = args[i];
    }
    auto provider = tm.providerRegistry().selectProvider("python", preferredProvider, true);
    if (!provider) {
      std::cerr << "stride python init: no Python environment provider (uv, venv, conda) is available on this host.\n";
      return 1;
    }
    std::filesystem::path envDest;
    if (projectScope) {
      std::string envDir = tm.effectiveEnvDir();
      if (envDir.empty()) {
        std::cerr << "stride python init: --project requires an active .stride_env. Run 'stride env create' first.\n";
        return 1;
      }
      envDest = std::filesystem::path(envDir) / "python" / profileName;
    } else {
      envDest = std::filesystem::path(tm.effectiveUserStrideDir()) / "python" / profileName;
    }
    strd::RequirementSpec spec;
    spec.kind = strd::RequirementKind::PythonEnv;
    spec.name = profileName;
    spec.envRoot = envDest.generic_string();
    spec.requiredPackages = packages;
    std::string err;
    std::cout << "Creating Python environment '" << profileName << "' via "
              << provider->providerId() << " at " << envDest.string() << "...\n";
    if (!provider->provision(spec, envDest.generic_string(), err)) {
      std::cerr << "stride python init: error: " << err << "\n";
      return 1;
    }
    auto resolved = provider->query(spec);
    strd::PythonInstallation inst;
    inst.name = profileName;
    inst.provider = provider->providerId();
    inst.envRoot = envDest.generic_string();
    inst.executable = resolved.executablePath;
    inst.source = "managed";
    inst.isDefault = tm.pythonInstallations.empty();
    if (!tm.setManualPython(inst, projectScope, err)) {
      std::cerr << "stride python init: failed to save config: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Python environment '" << profileName << "' ready (" << inst.executable << ")\n";
    return 0;
  }

  if (sub == "set") {
    if (args.size() < 2) {
      std::cerr << "Usage: stride python set <PythonExeOrVenvDir> [--name <Profile>] [--provider <id>] [--default] [--project]\n";
      return 1;
    }
    std::string target = args[1];
    std::string name = "Default";
    std::string provider = "manual";
    bool isDef = true;
    bool projectScope = false;
    for (size_t i = 2; i < args.size(); ++i) {
      if (args[i] == "--project") projectScope = true;
      else if (args[i] == "--default") isDef = true;
      else if (args[i] == "--name" && i + 1 < args.size()) {
        name = args[++i];
        isDef = false;
      } else if (args[i] == "--provider" && i + 1 < args.size()) {
        provider = args[++i];
      }
    }
    std::error_code ec;
    strd::PythonInstallation inst;
    inst.name = name;
    inst.provider = provider;
    inst.source = "manual";
    inst.isDefault = isDef;
    if (std::filesystem::is_directory(target, ec)) {
      inst.envRoot = target;
    } else {
      inst.executable = target;
    }
    std::string err;
    if (!tm.setManualPython(inst, projectScope, err)) {
      std::cerr << "stride python set: error: " << err << "\n";
      return 1;
    }
    std::cout << "[OK] Registered Python profile '" << name << "'\n";
    return 0;
  }

  if (sub == "verify") {
    std::string profile = args.size() >= 2 ? args[1] : "";
    const auto *py = tm.findPythonInstallation(profile);
    if (!py) {
      std::cerr << "stride python verify: no matching Python profile found.\n";
      return 1;
    }
    std::error_code ec;
    if (py->executable.empty() || !std::filesystem::exists(py->executable, ec)) {
      std::cerr << "[FAIL] Python executable not found: " << py->executable << "\n";
      return 1;
    }
    auto ctx = tm.preparePythonExecution(py->name, "python", {"--version"});
    int rc = executeExecutionContext(ctx);
    if (rc != 0) {
      std::cerr << "[FAIL] Python execution failed (exit code " << rc << ")\n";
      return 1;
    }
    std::cout << "[OK] Python profile '" << py->name << "' verified.\n";
    return 0;
  }

  std::cerr << "Unknown python subcommand '" << sub << "'. Use list, init, set, or verify.\n";
  return 1;
}

int handleDoctorCommand(const std::vector<std::string> &args, const std::string &strideRoot) {
  std::string targetSystem = args.empty() ? "" : args[0];
  std::cout << "=== Stride Doctor Diagnostic Check ===\n\n";

  // 1. STRIDEROOT check
  std::cout << "[1/6] Checking STRIDEROOT...\n";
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

  // 2. Stride Virtual Environment & Components
  std::cout << "\n[2/6] Checking Stride Environment & Components...\n";
  {
    strd::ComponentRegistry reg;
    strd::ComponentDiscoveryOptions opts;
    opts.strideRoot = strideRoot;
    std::vector<std::string> errs;
    reg.discover(opts, &errs);
    if (reg.activeEnvironment()) {
      std::cout << "  [OK] Active environment: " << reg.activeEnvironment()->envRoot
                << " (isolated: " << (reg.activeEnvironment()->isolated ? "on" : "off") << ")\n";
    } else {
      std::cout << "  [INFO] No active .stride_env (using global user directory: "
                << strd::ComponentRegistry::defaultUserStrideDir() << ")\n";
    }
    std::cout << "  [OK] Discovered " << reg.allComponents().size() << " component(s).\n";
    if (!targetSystem.empty()) {
      auto avail = strd::StrideSystem::listAvailableSystems(strideRoot);
      bool found = std::find(avail.begin(), avail.end(), targetSystem) != avail.end();
      std::cout << (found ? "  [OK] System '" : "  [WARN] System '") << targetSystem
                << (found ? "' is available.\n" : "' not found in STRIDEROOT or installed components.\n");
    }
  }

  // 3. Tools, SDKs, Python & Resource Providers
  std::cout << "\n[3/6] Checking Tools, SDKs & Resource Providers...\n";
  {
    strd::ToolManager tm(strideRoot);
    auto results = tm.verifyAll();
    int configuredCount = 0;
    for (const auto &r : results) {
      if (r.ok) {
        ++configuredCount;
        std::cout << "  [OK] " << r.name << " (" << r.source << ") -> " << r.resolvedPath << "\n";
      } else if (!r.resolvedPath.empty()) {
        std::cout << "  [WARN] " << r.name << " configured at " << r.resolvedPath
                  << " but missing expected files\n";
      } else if (!r.hint.empty()) {
        std::cout << "  [INFO] " << r.name << " [PROPRIETARY / MANUAL]: " << r.hint << "\n";
      }
    }
    std::cout << "  [INFO] Verified " << configuredCount << "/" << results.size()
              << " tool/SDK entries.\n";
    std::cout << "  [INFO] Python profiles configured: " << tm.pythonInstallations.size() << "\n";
    for (const auto &p : tm.providerRegistry().providers()) {
      if (p->isAvailableOnHost()) {
        std::cout << "  [OK] Provider available: " << p->providerId()
                  << " (" << p->kind() << ")\n";
      }
    }
  }

  // 4. PATH check
  std::cout << "\n[4/6] Checking PATH environment...\n";
  const char *pathEnv = std::getenv("PATH");
  if (pathEnv) {
    std::cout << "  [OK] System PATH is accessible.\n";
  } else {
    std::cout << "  [FAIL] PATH environment variable is empty or unavailable.\n";
  }

  // 5. C++ Host Compiler Check
  std::cout << "\n[5/6] Checking Host C++ Compiler / Toolchain...\n";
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

  // 6. VS Code Integration Check
  std::cout << "\n[6/6] Checking VS Code CLI...\n";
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
#define STRIDE_VERSION "0.2.0"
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

  if (firstArg == "check-registers") {
    std::vector<std::string> checkArgs(argv + 2, argv + argc);
    return strd::runCheckRegistersCommand(checkArgs, strideRoot);
  }

  if (firstArg == "devicegen") {
    std::vector<std::string> genArgs(argv + 2, argv + argc);
    return strd::runDevicegenCommand(genArgs, strideRoot);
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

  if (firstArg == "python") {
    std::vector<std::string> pyArgs;
    for (int i = 2; i < argc; ++i) {
      pyArgs.push_back(argv[i]);
    }
    return handlePythonCommand(pyArgs, strideRoot);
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
    std::vector<std::string> docArgs;
    for (int i = 2; i < argc; ++i) {
      docArgs.push_back(argv[i]);
    }
    return handleDoctorCommand(docArgs, strideRoot);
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
