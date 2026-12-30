#include "stridec/driver.hpp"
#include "stride/stridegen/componentregistry.hpp"
#include "stridec/board_builder.hpp"

#include "stride/stridegen/hardwareresolver.hpp"
#include "stride/stridegen/streamorder.hpp"
#include "stride/utils/astfunctions.h"
#include "stride/utils/logger.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "stride/parser/ast.h"
#include "stride/stridejit/strideenvironment.hpp"

#include "llvm/Object/Archive.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/Path.h"

#include <set>
#include <sstream>

namespace strd {

namespace {

bool parseOptionWithVal(const std::string &arg, size_t &i,
                        const std::vector<std::string> &args,
                        const std::string &prefix, std::string &outVal) {
  if (arg == prefix) {
    if (i + 1 < args.size()) {
      outVal = args[++i];
      if (outVal.size() >= 2 && ((outVal.front() == '"' && outVal.back() == '"') ||
                                 (outVal.front() == '\'' && outVal.back() == '\''))) {
        outVal = outVal.substr(1, outVal.size() - 2);
      }
      return true;
    }
  } else if (arg.rfind(prefix + "=", 0) == 0) {
    outVal = arg.substr(prefix.length() + 1);
    if (outVal.size() >= 2 && ((outVal.front() == '"' && outVal.back() == '"') ||
                               (outVal.front() == '\'' && outVal.back() == '\''))) {
      outVal = outVal.substr(1, outVal.size() - 2);
    }
    return true;
  }
  return false;
}

} // namespace

void printHelp(std::ostream &os, const char *progName) {
  os << "Stride Compiler (stridec) - Clang-compatible AOT Driver\n\n"
     << "Usage: " << progName << " [options] <input1.stride> [input2.stride ...]\n\n"
     << "Target & Architecture Selection:\n"
     << "  --target=<triple>, -target <triple>, --target-triple=<triple>\n"
     << "                                       Set LLVM target triple (e.g. thumbv6m-none-eabi, arm-none-eabi, avr)\n"
     << "  -mcpu=<cpu>, --mcpu=<cpu>, -march=<arch>\n"
     << "                                       Set target CPU / architecture (e.g. cortex-m0plus, cortex-m4, atmega328p)\n"
     << "  --target-features=<features>         Comma-separated LLVM target feature flags (e.g. +vfp4)\n"
     << "  --boardOverride=<name>               Override hardware board from 'use <System> on <Board>'\n\n"
     << "Code Generation & Relocation Options:\n"
     << "  -fPIC, -fno-PIC                      Generate position-independent code / static relocation\n"
     << "  -fropi, -frwpi, -fropi-rwpi          Read-only / read-write position independence\n"
     << "  -mcmodel=<model>, --code-model=<model>\n"
     << "                                       Code model: tiny, small, kernel, medium, large\n"
     << "  -Wconversion, --report-conversions   Warn about conversions that can lose data\n"
     << "  -femit-all-functions, --emit-all-functions, --compile-functions\n"
     << "                                       Force code generation for all root-level functions\n"
     << "  --emit-domain-state                  Emit __stride_<Domain>_state global buffers in object output\n"
     << "  --show-order                         Print each module's and domain's streams in the order they run\n"
     << "  --warn-order                         Warn about reads of the previous tick's value and entities written twice\n"
     << "  -O0, -O1, -O2, -O3, -Os, -Oz         Optimization level\n"
     << "  -g, -g2, -g3                         Generate full DWARF debug information\n"
     << "  -gline-tables-only, -g1              Generate line table debug information only\n"
     << "  -g0                                  Disable debug information\n"
     << "  -fvectorize, -fno-vectorize          Enable / disable vectorization\n"
     << "  -funroll-loops, -fno-unroll-loops    Enable / disable loop unrolling\n"
     << "  --build-type=<type>                  Build preset: debug, release, relwithdebinfo, minsizerel\n"
     << "  -c                                   Compile to an object file (the default; kept for Clang compatibility)\n\n"
     << "Output Options:\n"
     << "  -o <file>                            Output object (.o/.obj) or archive (.a)\n"
     << "  --emit-header=<file>, --header-out=<file>\n"
     << "                                       Output C interface header file (.h)\n"
     << "  -MD, -MF <file.d>, --depfile=<file.d>\n"
     << "                                       Write Make/Ninja dependency file (.d) for incremental builds\n"
     << "  --domain=<name>, -domain <name>      Specific domain to generate header for\n"
     << "  --strict                             Make a String write that can be cut off an error\n"
     << "  --no-validate                        Skip the program checks run after resolving\n"
     << "                                       (domain resources, rates, sizes, properties)\n"
     << "  --no-bounds-check                    Disable runtime array bounds checks and OOB status\n\n"
     << "Arduino Pre-built Library Options:\n"
     << "  --emit-arduino-lib=<dir>, --arduino-lib=<dir>\n"
     << "                                       Output an Arduino-compatible precompiled library bundle\n"
     << "  --arduino-name=<name>                Name of the Arduino library (default: derived from input)\n"
     << "  --arduino-arch=<arch>                Target architecture: arm (default), all\n"
     << "  --arduino-mcu=<mcus>                 Comma-separated list of target MCUs (e.g. cortex-m0plus,cortex-m4)\n"
     << "  --arduino-author=<author>            Author name for library.properties (default: Stride)\n"
     << "  --arduino-version=<ver>              Library version for library.properties (default: 1.0.0)\n\n"
     << "Feature Toggle Options:\n"
     << "  -D <name>, -D<name>                  Enable feature or variant (e.g. -D Audio, -D Pico::RT2030)\n"
     << "  --feature <name>, --feature=<name>   Enable feature or variant\n"
     << "  --features <list>, --features=<list> Enable comma-separated list of features\n"
     << "  --no-feature <name>                  Explicitly disable feature or variant\n"
     << "  --no-default-features                Disable declared default features\n\n"
     << "Include & Path Options:\n"
     << "  -I <dir>, -I<dir>                    Add directory to .stride include search path\n"
     << "  -isystem <dir>                       Add system include directory\n"
     << "  --strideroot=<dir>                   Custom Stride root directory\n\n"
     << "Driver Options:\n"
     << "  -v, --verbose                        Enable verbose output\n"
     << "  -h, --help                           Display this help message\n"
     << "  --version                            Display compiler version\n\n"
     << "Examples:\n"
     << "  " << progName << " -c sensor.stride -o sensor.o --emit-header=sensor.h\n"
     << "  " << progName << " -c math.stride filters.stride -o dsp.o --emit-header=dsp.h --emit-all-functions\n"
     << "  " << progName << " -c dsp.stride --target=thumbv6m-none-eabi -mcpu=cortex-m0plus -o dsp.o --emit-header=dsp.h\n"
     << "  " << progName << " --emit-arduino-lib=SensorDSP sensor_dsp.stride\n\n"
     << "Board firmware is built by 'stride build' and uploaded by 'stride flash'.\n";
}

#ifndef STRIDE_VERSION
#define STRIDE_VERSION "0.2.0"
#endif

void printVersion(std::ostream &os) {
  os << "stridec version " << STRIDE_VERSION << " (compatible with LLVM/Clang driver interface)\n";
}

bool parseCommandLine(const std::vector<std::string> &args, StridecOptions &opts,
                      std::string &errorMessage) {
  if (args.empty()) {
    opts.showHelp = true;
    return true;
  }

  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &arg = args[i];
    if (arg.empty()) {
      continue;
    }

    if (arg == "-h" || arg == "--help" || arg == "-help") {
      opts.showHelp = true;
      return true;
    } else if (arg == "--version" || arg == "-version" || (arg == "-v" && args.size() == 1)) {
      opts.showVersion = true;
      return true;
    } else if (arg == "-v" || arg == "--verbose") {
      opts.verbose = true;
      // The compiler's trace: each function, call and expression it compiles
      strd::Logger::enableDebug();
    } else if (arg == "-c") {
      opts.compileOnly = true;
      continue;
    } else if (arg == "--emit-domain-state") {
      opts.emitDomainState = true;
      continue;
    } else if (arg == "--show-order") {
      opts.showOrder = true;
      continue;
    } else if (arg == "--warn-order") {
      opts.warnOrder = true;
      continue;
    } else if (arg == "--upload" || arg == "--flash" || arg == "-P" ||
               arg == "--port" || arg.rfind("--port=", 0) == 0) {
      errorMessage = "error: stridec does not build or upload firmware ('" +
                     arg + "'); use 'stride flash <file.stride>'";
      return false;
    } else if (arg == "--strict") {
      opts.strict = true;
      continue;
    } else if (arg == "--no-validate") {
      opts.validate = false;
      continue;
    } else if (arg == "--no-bounds-check") {
      opts.boundsCheck = false;
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--boardOverride", opts.boardName)) {
      continue;
    } else if (arg == "-g" || arg == "-g2" || arg == "-g3") {
      opts.debugInfo = true;
      opts.debugInfoLevel = "full";
    } else if (arg == "-gline-tables-only" || arg == "-g1") {
      opts.debugInfo = true;
      opts.debugInfoLevel = "line-tables-only";
    } else if (arg == "-g0") {
      opts.debugInfo = false;
      opts.debugInfoLevel = "none";
    } else if (arg == "-fvectorize") {
      opts.vectorize = true;
      opts.noVectorize = false;
    } else if (arg == "-fno-vectorize") {
      opts.noVectorize = true;
      opts.vectorize = false;
    } else if (arg == "-funroll-loops") {
      opts.unrollLoops = true;
      opts.noUnrollLoops = false;
    } else if (arg == "-fno-unroll-loops") {
      opts.noUnrollLoops = true;
      opts.unrollLoops = false;
    } else if (arg == "-O0") {
      opts.optimizationLevel = 0;
    } else if (arg == "-O1") {
      opts.optimizationLevel = 1;
    } else if (arg == "-O2" || arg == "-Os" || arg == "-Oz") {
      opts.optimizationLevel = 2;
    } else if (arg == "-O3") {
      opts.optimizationLevel = 3;
    } else if (arg == "-fPIC" || arg == "-fpic" || arg == "-fPIE" || arg == "-fpie") {
      opts.relocModel = "pic";
    } else if (arg == "-fno-PIC" || arg == "-fno-pic" || arg == "-fno-PIE" || arg == "-fno-pie") {
      opts.relocModel = "static";
    } else if (arg == "-fropi") {
      opts.relocModel = "ropi";
    } else if (arg == "-frwpi") {
      opts.relocModel = "rwpi";
    } else if (arg == "-fropi-rwpi") {
      opts.relocModel = "ropi-rwpi";
    } else if (arg == "-Wconversion" || arg == "--report-conversions") {
      opts.reportConversions = true;
    } else if (arg == "-femit-all-functions" || arg == "--emit-all-functions" ||
               arg == "-compile-functions" || arg == "--compile-functions") {
      opts.emitAllFunctions = true;
    } else if (arg.rfind("-O", 0) == 0) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--build-type", opts.buildType) ||
               parseOptionWithVal(arg, i, args, "-build-type", opts.buildType)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "-o", opts.outputFile)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--target", opts.targetTriple) ||
               parseOptionWithVal(arg, i, args, "-target", opts.targetTriple) ||
               parseOptionWithVal(arg, i, args, "--target-triple", opts.targetTriple)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "-mcpu", opts.targetCPU) ||
               parseOptionWithVal(arg, i, args, "--mcpu", opts.targetCPU)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "-march", opts.targetCPU)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "-mcmodel", opts.codeModel) ||
               parseOptionWithVal(arg, i, args, "--code-model", opts.codeModel)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--emit-header", opts.headerFile) ||
               parseOptionWithVal(arg, i, args, "-emit-header", opts.headerFile) ||
               parseOptionWithVal(arg, i, args, "--header-out", opts.headerFile) ||
               parseOptionWithVal(arg, i, args, "-header-out", opts.headerFile)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--domain", opts.domainName) ||
               parseOptionWithVal(arg, i, args, "-domain", opts.domainName)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--emit-arduino-lib", opts.arduinoLibDir) ||
               parseOptionWithVal(arg, i, args, "-emit-arduino-lib", opts.arduinoLibDir) ||
               parseOptionWithVal(arg, i, args, "--arduino-lib", opts.arduinoLibDir) ||
               parseOptionWithVal(arg, i, args, "-arduino-lib", opts.arduinoLibDir)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--arduino-name", opts.arduinoLibName) ||
               parseOptionWithVal(arg, i, args, "-arduino-name", opts.arduinoLibName)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--arduino-arch", opts.arduinoLibArch) ||
               parseOptionWithVal(arg, i, args, "-arduino-arch", opts.arduinoLibArch)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--arduino-mcu", opts.arduinoLibMcu) ||
               parseOptionWithVal(arg, i, args, "-arduino-mcu", opts.arduinoLibMcu)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--arduino-author", opts.arduinoAuthor) ||
               parseOptionWithVal(arg, i, args, "-arduino-author", opts.arduinoAuthor)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--arduino-version", opts.arduinoVersion) ||
               parseOptionWithVal(arg, i, args, "-arduino-version", opts.arduinoVersion)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--target-features", opts.targetFeatures)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--strideroot", opts.strideRoot)) {
      continue;
    } else if (arg.rfind("-L", 0) == 0) {
      if (arg.length() > 2) {
        opts.libPaths.push_back(arg.substr(2));
      } else if (i + 1 < args.size()) {
        opts.libPaths.push_back(args[++i]);
      } else {
        errorMessage = "error: -L requires an argument";
        return false;
      }
      continue;
    } else if (std::string libPathVal; parseOptionWithVal(arg, i, args, "--lib-path", libPathVal)) {
      opts.libPaths.push_back(libPathVal);
      continue;
    } else if (std::string compVal; parseOptionWithVal(arg, i, args, "--component", compVal)) {
      opts.components.push_back(compVal);
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--manifest", opts.manifestPath)) {
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--env", opts.envDir)) {
      continue;
    } else if (arg == "--no-external-libs") {
      opts.noExternalLibs = true;
      continue;
    } else if (arg == "--allow-native") {
      opts.allowNative = true;
      opts.noNative = false;
      continue;
    } else if (arg == "--no-native") {
      opts.noNative = true;
      opts.allowNative = false;
      continue;
    } else if (arg == "--allow-system-libs") {
      opts.allowSystemLibs = true;
      continue;
    } else if (std::string sysLibVal; parseOptionWithVal(arg, i, args, "--allow-system-lib", sysLibVal)) {
      opts.allowedSystemLibs.push_back(sysLibVal);
      continue;
    } else if (arg == "--verify-sig") {
      opts.verifySig = true;
      opts.trustUnsigned = false;
      continue;
    } else if (arg == "--trust-unsigned") {
      opts.trustUnsigned = true;
      opts.verifySig = false;
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--keyring", opts.keyringPath)) {
      continue;
    } else if (arg == "--deny-warnings") {
      opts.denyWarnings = true;
      continue;
    } else if (arg == "--allow-hardware-override") {
      opts.allowHardwareOverride = true;
      continue;
    } else if (arg == "-MD") {
      opts.emitDepfile = true;
      continue;
    } else if (arg == "-MF") {
      if (i + 1 < args.size()) {
        opts.depfilePath = args[++i];
        opts.emitDepfile = true;
      } else {
        errorMessage = "error: -MF requires a file path";
        return false;
      }
      continue;
    } else if (parseOptionWithVal(arg, i, args, "--depfile", opts.depfilePath)) {
      opts.emitDepfile = true;
      continue;
    } else if (arg == "--no-default-features") {
      opts.noDefaultFeatures = true;
      continue;
    } else if (arg.rfind("-D", 0) == 0) {
      if (arg.length() > 2) {
        opts.featureToggles.push_back(arg.substr(2));
      } else if (i + 1 < args.size()) {
        opts.featureToggles.push_back(args[++i]);
      } else {
        errorMessage = "error: -D requires an argument";
        return false;
      }
      continue;
    } else if (std::string featVal; parseOptionWithVal(arg, i, args, "--feature", featVal)) {
      opts.featureToggles.push_back(featVal);
      continue;
    } else if (std::string featsVal; parseOptionWithVal(arg, i, args, "--features", featsVal)) {
      std::stringstream ss(featsVal);
      std::string item;
      while (std::getline(ss, item, ',')) {
        if (!item.empty()) {
          opts.featureToggles.push_back(item);
        }
      }
      continue;
    } else if (std::string noFeatVal; parseOptionWithVal(arg, i, args, "--no-feature", noFeatVal)) {
      opts.disabledFeatures.push_back(noFeatVal);
      continue;
    } else if (arg.rfind("-I", 0) == 0) {
      if (arg.length() > 2) {
        opts.includeDirs.push_back(arg.substr(2));
      } else if (i + 1 < args.size()) {
        opts.includeDirs.push_back(args[++i]);
      } else {
        errorMessage = "error: -I requires an argument";
        return false;
      }
    } else if (arg == "-isystem") {
      if (i + 1 < args.size()) {
        opts.includeDirs.push_back(args[++i]);
      } else {
        errorMessage = "error: -isystem requires an argument";
        return false;
      }
    } else if (!arg.empty() && arg[0] == '-') {
      errorMessage = "unknown command-line option '" + arg + "'";
      return false;
    } else {
      opts.inputFiles.push_back(arg);
    }
  }

  return true;
}

std::vector<ArduinoTarget> getSupportedArduinoTargets(const std::string &arch) {
  std::vector<ArduinoTarget> targets;
  if (arch == "arm" || arch == "*" || arch == "all") {
    targets.push_back({"cortex-m0plus", "thumbv6m-none-eabi", "cortex-m0plus", "", "cortex-m0plus"});
    targets.push_back({"cortex-m3", "thumbv7m-none-eabi", "cortex-m3", "", "cortex-m3"});
    targets.push_back({"cortex-m4", "thumbv7em-none-eabi", "cortex-m4", "", "cortex-m4"});
    // eabi (softfp), as Arduino's mbed cores (Portenta H7) compile: before
    // triples were normalized, "eabihf" here produced softfp code anyway.
    targets.push_back({"cortex-m7", "thumbv7em-none-eabi", "cortex-m7", "+vfp4", "cortex-m7"});
    targets.push_back({"cortex-m33", "thumbv8m.main-none-eabi", "cortex-m33", "", "cortex-m33"});
  }
  return targets;
}

bool writeStaticArchive(const std::string &archivePath,
                        const std::vector<std::string> &memberPaths,
                        std::string &errorMsg) {
  std::vector<llvm::NewArchiveMember> members;
  for (const auto &path : memberPaths) {
    llvm::Expected<llvm::NewArchiveMember> memberOrErr =
        llvm::NewArchiveMember::getFile(path, /*Deterministic=*/true);
    if (!memberOrErr) {
      errorMsg = llvm::toString(memberOrErr.takeError());
      return false;
    }
    memberOrErr->MemberName = llvm::sys::path::filename(memberOrErr->MemberName);
    members.push_back(std::move(*memberOrErr));
  }

  std::filesystem::path parentDir = std::filesystem::path(archivePath).parent_path();
  if (!parentDir.empty()) {
    std::filesystem::create_directories(parentDir);
  }

  llvm::Error err = llvm::writeArchive(
      archivePath,
      members,
#if LLVM_VERSION_MAJOR >= 18
      llvm::SymtabWritingMode::NormalSymtab,
#else
      /*WriteSymtab=*/true,
#endif
      llvm::object::Archive::K_GNU,
      /*Deterministic=*/true,
      /*Thin=*/false);

  if (err) {
    errorMsg = llvm::toString(std::move(err));
    return false;
  }
  return true;
}

bool emitArduinoLibrary(const StridecOptions &opts, std::ostream &out,
                        std::ostream &err) {
  if (opts.inputFiles.empty()) {
    err << "stridec: error: no input files\n";
    return false;
  }

  for (const auto &inputFile : opts.inputFiles) {
    if (!std::filesystem::exists(inputFile)) {
      err << "stridec: error: no such file or directory: '" << inputFile << "'\n";
      return false;
    }
  }

  std::string libName = opts.arduinoLibName;
  if (libName.empty()) {
    if (!opts.domainName.empty()) {
      libName = opts.domainName;
    } else {
      libName = std::filesystem::path(opts.inputFiles[0]).stem().string();
    }
  }

  std::vector<ArduinoTarget> available = getSupportedArduinoTargets(opts.arduinoLibArch);
  std::vector<ArduinoTarget> selected;
  if (!opts.arduinoLibMcu.empty()) {
    std::set<std::string> requestedMcus;
    std::stringstream ss(opts.arduinoLibMcu);
    std::string item;
    while (std::getline(ss, item, ',')) {
      if (!item.empty()) requestedMcus.insert(item);
    }
    for (const auto &t : available) {
      if (requestedMcus.count(t.mcu)) {
        selected.push_back(t);
      }
    }
    if (selected.empty()) {
      err << "stridec: error: no matching MCU targets found for '" << opts.arduinoLibMcu << "'\n";
      return false;
    }
  } else {
    selected = available;
  }

  std::filesystem::path root(opts.arduinoLibDir);
  std::filesystem::path srcDir = root / "src";
  std::filesystem::path examplesDir = root / "examples" / (libName + "Demo");

  std::error_code ec;
  std::filesystem::create_directories(srcDir, ec);
  std::filesystem::create_directories(examplesDir, ec);

  // 1. Emit C Header
  std::filesystem::path headerPath = srcDir / (libName + ".h");
  if (opts.verbose) {
    out << "Generating Arduino library header: " << headerPath.string() << "\n";
  }
  {
    strd::StrideEnvironment headerEnv(opts.strideRoot);
    // Once is enough: the archives below compile the same sources
    headerEnv.setValidate(opts.validate);
    headerEnv.setBoundsCheck(opts.boundsCheck);
    for (const auto &inc : opts.includeDirs) {
      headerEnv.addIncludePath(inc);
    }
    if (!headerEnv.generateIr(opts.inputFiles, opts.emitAllFunctions)) {
      err << "stridec: error: failed to generate IR for C header\n";
      return false;
    }
    if (!headerEnv.emitCHeader(headerPath.string(), opts.domainName)) {
      err << "stridec: error: failed to write header file: " << headerPath.string() << "\n";
      return false;
    }
  }

  // 2. Emit C++ compatibility stub
  std::filesystem::path stubPath = srcDir / (libName + ".cpp");
  {
    std::ofstream stubFile(stubPath);
    if (!stubFile) {
      err << "stridec: error: failed to write stub file: " << stubPath.string() << "\n";
      return false;
    }
    stubFile << "// Stride precompiled library stub for Arduino\n"
             << "// Compatibility stub for tools requiring at least one source file in src/\n"
             << "#include \"" << libName << ".h\"\n";
  }

  // 3. Emit library.properties
  std::filesystem::path propsPath = root / "library.properties";
  {
    std::ofstream propsFile(propsPath);
    if (!propsFile) {
      err << "stridec: error: failed to write library.properties: " << propsPath.string() << "\n";
      return false;
    }
    propsFile << "name=" << libName << "\n"
              << "version=" << opts.arduinoVersion << "\n"
              << "author=" << opts.arduinoAuthor << "\n"
              << "maintainer=" << opts.arduinoAuthor << " <info@stridelang.org>\n"
              << "sentence=Precompiled Stride library for Arduino\n"
              << "paragraph=Precompiled Stride digital signal processing and logic library targeting ARM Cortex microcontrollers.\n"
              << "category=Data Processing\n"
              << "url=https://stridelang.org\n"
              << "architectures=" << opts.arduinoLibArch << "\n"
              << "dot_a_linkage=true\n"
              << "precompiled=full\n"
              << "ldflags=-l" << libName << " -lm\n"
              << "includes=" << libName << ".h\n";
  }

  // 4. Emit Example Demo Sketch
  std::filesystem::path demoPath = examplesDir / (libName + "Demo.ino");
  {
    std::ofstream demoFile(demoPath);
    if (demoFile) {
      demoFile << "#include <" << libName << ".h>\n\n"
               << "void setup() {\n"
               << "  Serial.begin(115200);\n"
               << "  while (!Serial && millis() < 2000);\n"
               << "  Serial.println(\"" << libName << " Arduino library initialized.\");\n"
               << "}\n\n"
               << "void loop() {\n"
               << "  delay(1000);\n"
               << "}\n";
    }
  }

  // 5. Build static archives for each selected target MCU
  for (const auto &target : selected) {
    if (opts.verbose) {
      out << "Compiling pre-built library for MCU " << target.mcu << " (" << target.triple << ")\n";
    }
    std::filesystem::path targetDir = srcDir / target.subfolder;
    std::filesystem::create_directories(targetDir, ec);

    std::filesystem::path tempObj = targetDir / (libName + ".o");
    std::filesystem::path archivePath = targetDir / ("lib" + libName + ".a");

    std::string features = !opts.targetFeatures.empty() ? opts.targetFeatures : target.features;
    strd::StrideEnvironment env(opts.strideRoot);
    // Before generating IR: the sizes, offsets and pointer-sized integers
    // computed then, and the optimizer's cost model, come from the target
    env.setTarget(target.triple, target.cpu, features);
  env.setStrict(opts.strict);
  env.setValidate(opts.validate);
  env.setBoundsCheck(opts.boundsCheck);
  // The functions the generated header declares
  env.setHostInterface(true);
  env.setAllowNative(opts.allowNative && !opts.noNative);
  env.setAllowSystemLibs(opts.allowSystemLibs);
  env.setAllowedSystemLibs(opts.allowedSystemLibs);
  env.setDenyWarnings(opts.denyWarnings);
  {
    ComponentDiscoveryOptions compOpts;
    compOpts.strideRoot =
        opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                                : opts.strideRoot;
    compOpts.envDir = opts.envDir;
    compOpts.libPaths = opts.libPaths;
    compOpts.explicitComponents = opts.components;
    compOpts.noExternalLibs = opts.noExternalLibs;
    compOpts.allowHardwareOverride = opts.allowHardwareOverride;
    compOpts.verifySig = opts.verifySig;
    compOpts.keyringPath = opts.keyringPath;
    env.setComponentDiscoveryOptions(compOpts);
  }
    for (const auto &inc : opts.includeDirs) {
      env.addIncludePath(inc);
    }
    if (!env.generateIr(opts.inputFiles, opts.emitAllFunctions)) {
      err << "stridec: error: IR compilation failed for target " << target.mcu << "\n";
      return false;
    }

    if (!env.emitObjectFile(tempObj.string(), target.triple, target.cpu, features, "static", opts.codeModel)) {
      err << "stridec: error: failed to emit object file for target " << target.mcu << "\n";
      return false;
    }

    std::string arcErr;
    if (!writeStaticArchive(archivePath.string(), {tempObj.string()}, arcErr)) {
      err << "stridec: error: failed to create static archive " << archivePath.string()
          << ": " << arcErr << "\n";
      std::filesystem::remove(tempObj, ec);
      return false;
    }
    std::filesystem::remove(tempObj, ec);
  }

  if (opts.verbose) {
    out << "Successfully generated Arduino pre-built library in: " << root.string() << "\n";
  }
  return true;
}

int runStridec(const std::vector<std::string> &args, std::ostream &out,
               std::ostream &err) {
  StridecOptions opts;
  std::string errorMessage;

  if (!parseCommandLine(args, opts, errorMessage)) {
    err << "stridec: " << errorMessage << "\n";
    printHelp(err, "stridec");
    return 1;
  }

  if (opts.showHelp) {
    printHelp(out, "stridec");
    return 0;
  }

  if (opts.showVersion) {
    printVersion(out);
    return 0;
  }

  if (opts.inputFiles.empty()) {
    err << "stridec: error: no input files\n";
    return 1;
  }

  if (opts.outputFile.empty() && opts.headerFile.empty() &&
      opts.arduinoLibDir.empty()) {
    err << "stridec: error: no output specified. Use -o <file.o|.a>, --emit-header=<file.h>, or --emit-arduino-lib=<dir>\n";
    return 1;
  }

  auto endsWith = [](const std::string &str, const std::string &suffix) {
    return str.size() >= suffix.size() &&
           str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
  };

  // Linked firmware belongs to 'stride build'; with -c an .elf name is just an
  // object file.
  if (endsWith(opts.outputFile, ".hex") ||
      (!opts.compileOnly && endsWith(opts.outputFile, ".elf"))) {
    err << "stridec: error: stridec does not build firmware ('-o "
        << opts.outputFile << "'); use 'stride build <file.stride> -o "
        << opts.outputFile << "'\n";
    return 1;
  }

  // Handle Arduino precompiled library output if requested
  if (!opts.arduinoLibDir.empty()) {
    if (!emitArduinoLibrary(opts, out, err)) {
      return 1;
    }
    if (opts.outputFile.empty() && opts.headerFile.empty()) {
      return 0;
    }
  }

  for (const auto &inputFile : opts.inputFiles) {
    if (!std::filesystem::exists(inputFile)) {
      err << "stridec: error: no such file or directory: '" << inputFile << "'\n";
      return 1;
    }
  }

  strd::StrideEnvironment env(opts.strideRoot);
  env.setAllowNative(opts.allowNative && !opts.noNative);
  env.setAllowSystemLibs(opts.allowSystemLibs);
  env.setAllowedSystemLibs(opts.allowedSystemLibs);
  env.setDenyWarnings(opts.denyWarnings);
  {
    ComponentDiscoveryOptions compOpts;
    compOpts.strideRoot =
        opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                                : opts.strideRoot;
    compOpts.envDir = opts.envDir;
    compOpts.libPaths = opts.libPaths;
    compOpts.explicitComponents = opts.components;
    compOpts.noExternalLibs = opts.noExternalLibs;
    compOpts.allowHardwareOverride = opts.allowHardwareOverride;
    compOpts.verifySig = opts.verifySig;
    compOpts.keyringPath = opts.keyringPath;
    env.setComponentDiscoveryOptions(compOpts);
  }
  if (!opts.boardName.empty()) {
    env.setBoardOverride(opts.boardName);
  }
  if (opts.targetTriple.empty() && !opts.inputFiles.empty()) {
    BoardSpec spec;
    std::string inspectErr;
    std::string effectiveRoot =
        opts.strideRoot.empty() ? ASTFunctions::getDefaultStrideRoot()
                                : opts.strideRoot;
    if (inspectProgramBoard(opts.inputFiles[0], effectiveRoot, opts.boardName,
                            spec, inspectErr)) {
      HardwareResolver hwResolver(effectiveRoot);
      ComponentRegistry compReg;
      ComponentDiscoveryOptions compOpts;
      compOpts.strideRoot = effectiveRoot;
      compOpts.envDir = opts.envDir;
      compOpts.libPaths = opts.libPaths;
      compOpts.noExternalLibs = opts.noExternalLibs;
      compReg.discover(compOpts, nullptr);
      hwResolver.addComponents(compReg);
      hwResolver.setAllowHardwareOverride(opts.allowHardwareOverride);
      std::error_code pathErr;
      auto programDir =
          std::filesystem::absolute(opts.inputFiles[0], pathErr).parent_path();
      if (!pathErr) {
        hwResolver.addSearchDirectory(programDir.generic_string());
      }
      if (auto hw = hwResolver.resolve(spec.platformName, spec.boardName)) {
        opts.targetTriple = hw->stringProperty("triple");
        if (opts.targetCPU.empty()) {
          opts.targetCPU = hw->stringProperty("cpu");
        }
      }
    }
  }
  if (!opts.targetTriple.empty()) {
    env.setTarget(opts.targetTriple, opts.targetCPU, opts.targetFeatures);
  }
  for (const auto &inc : opts.includeDirs) {
    env.addIncludePath(inc);
  }

  if (opts.noDefaultFeatures) {
    env.setUseDefaultFeatures(false);
  }
  for (const auto &feat : opts.disabledFeatures) {
    env.disableFeature(feat);
  }
  for (const auto &feat : opts.featureToggles) {
    if (llvm::Error featErr = env.enableFeature(feat)) {
      err << "stridec: error: " << llvm::toString(std::move(featErr)) << "\n";
      return 1;
    }
  }

  if (!opts.buildType.empty()) {
    std::string bt = opts.buildType;
    for (auto &c : bt) {
      c = static_cast<char>(std::tolower(c));
    }
    if (bt == "debug") {
      env.setBuildType(strd::BuildType::Debug);
    } else if (bt == "release") {
      env.setBuildType(strd::BuildType::Release);
    } else if (bt == "relwithdebinfo") {
      env.setBuildType(strd::BuildType::RelWithDebInfo);
    } else if (bt == "minsizerel") {
      env.setBuildType(strd::BuildType::MinSizeRel);
    }
  }

  if (opts.debugInfo) {
    env.enableDebugInfo(true);
    if (opts.debugInfoLevel == "line-tables-only") {
      env.setDebugInfoLevel(strd::DebugInfoLevel::LineTablesOnly);
    } else {
      env.setDebugInfoLevel(strd::DebugInfoLevel::Full);
    }
  }

  if (opts.optimizationLevel >= 0) {
    env.setOptimizationLevel(opts.optimizationLevel);
  }
  env.setStrict(opts.strict);
  env.setValidate(opts.validate);
  env.setBoundsCheck(opts.boundsCheck);
  // The functions the generated header declares
  env.setHostInterface(true);

  if (opts.verbose) {
    out << "Compiling " << opts.inputFiles.size() << " Stride file(s):\n";
    for (const auto &inputFile : opts.inputFiles) {
      out << "  " << inputFile << "\n";
    }
    if (!opts.targetTriple.empty()) {
      out << "Target Triple: " << opts.targetTriple << "\n";
    }
    if (!opts.targetCPU.empty()) {
      out << "Target CPU: " << opts.targetCPU << "\n";
    }
    if (opts.emitAllFunctions) {
      out << "Emit All Functions: enabled\n";
    }
  }

  bool ok = env.generateIr(opts.inputFiles, opts.emitAllFunctions);
  if (!ok) {
    err << "stridec: error: compilation failed\n";
    return 1;
  }
  if (opts.emitDomainState) {
    env.emitDomainStateBuffers();
  }
  if (opts.showOrder) {
    for (const auto &tree : env.trees()) {
      out << strd::StreamOrder::report(tree);
    }
  }
  if (opts.warnOrder) {
    // file:line:column: warning: ... is the format editors parse
    for (const auto &tree : env.trees()) {
      for (const auto &warning : strd::StreamOrder::warnings(tree)) {
        err << warning.filename << ":" << warning.lineNumber;
        if (warning.columnNumber > 0) {
          err << ":" << warning.columnNumber;
        }
        err << (warning.severity == strd::LangError::Info ? ": note: "
                                                           : ": warning: ")
            << warning.getMessage() << " [-Worder]\n";
        // The move the warning offers, as a note on the same line
        if (warning.moveBelowLine > 0) {
          err << warning.filename << ":" << warning.lineNumber
              << ": note: fix: move this stream below line "
              << warning.moveBelowLine << " [-Worder]\n";
        }
      }
    }
  }

  if (opts.reportConversions) {
    // file:line:column: warning: ... is the format editors parse
    for (const auto &warning : env.getConversionWarnings()) {
      err << warning.filename << ":" << warning.lineNumber;
      if (warning.columnNumber > 0) {
        err << ":" << warning.columnNumber;
      }
      err << ": warning: conversion from '" << warning.errorTokens[0]
          << "' to '" << warning.errorTokens[1] << "' "
          << warning.errorTokens[2] << " [-Wconversion]\n";
    }
  }

  // 1. Emit C Header if requested
  if (!opts.headerFile.empty()) {
    if (opts.verbose) {
      out << "Generating C header: " << opts.headerFile << "\n";
    }
    if (!env.emitCHeader(opts.headerFile, opts.domainName)) {
      err << "stridec: error: failed to write header file to '" << opts.headerFile << "'\n";
      return 1;
    }
  }

  // 2. Emit Object File or Static Archive if requested
  if (!opts.outputFile.empty()) {
    bool isArchive = false;
    if (opts.outputFile.size() >= 2 && opts.outputFile.substr(opts.outputFile.size() - 2) == ".a") {
      isArchive = true;
    }

    if (opts.verbose) {
      out << (isArchive ? "Emitting static archive: " : "Emitting object file: ") << opts.outputFile << "\n";
    }

    std::string effectiveCPU = opts.targetCPU;
    if (effectiveCPU == "x86_64") {
      effectiveCPU = "x86-64";
    }

    std::error_code ec;
    std::string effectiveObj = isArchive ? (opts.outputFile + ".tmp.o") : opts.outputFile;
    if (!env.emitObjectFile(effectiveObj, opts.targetTriple, effectiveCPU,
                            opts.targetFeatures, opts.relocModel, opts.codeModel)) {
      err << "stridec: error: failed to write object file to '" << effectiveObj << "'\n";
      return 1;
    }

    if (isArchive) {
      std::string arcErr;
      if (!writeStaticArchive(opts.outputFile, {effectiveObj}, arcErr)) {
        err << "stridec: error: failed to create static archive: " << arcErr << "\n";
        std::filesystem::remove(effectiveObj, ec);
        return 1;
      }
      std::filesystem::remove(effectiveObj, ec);
    }
  }

  // 3. Emit Make/Ninja dependency file (.d) if requested (-MD / -MF / --depfile)
  if (opts.emitDepfile || !opts.depfilePath.empty()) {
    std::string depPath = opts.depfilePath;
    if (depPath.empty()) {
      if (!opts.outputFile.empty()) {
        depPath = opts.outputFile + ".d";
      } else if (!opts.headerFile.empty()) {
        depPath = opts.headerFile + ".d";
      } else if (!opts.inputFiles.empty()) {
        depPath = opts.inputFiles[0] + ".d";
      }
    }
    if (!depPath.empty()) {
      auto escapeMakePath = [](const std::string &p) {
        std::string g = std::filesystem::path(p).generic_string();
        std::string out;
        out.reserve(g.size());
        for (char c : g) {
          if (c == ' ') out += "\\ ";
          else out.push_back(c);
        }
        return out;
      };
      std::error_code ec;
      std::filesystem::path dp(depPath);
      if (!dp.parent_path().empty()) {
        std::filesystem::create_directories(dp.parent_path(), ec);
      }
      std::set<std::string> deps;
      for (const auto &inFile : opts.inputFiles) {
        deps.insert(std::filesystem::weakly_canonical(inFile, ec).generic_string());
      }
      for (const auto &comp : env.activeComponents()) {
        std::filesystem::path compRoot(comp.rootDir);
        if (std::filesystem::exists(compRoot / "Component.stride", ec)) {
          deps.insert((compRoot / "Component.stride").generic_string());
        }
        if (std::filesystem::exists(comp.srcDir(), ec)) {
          for (const auto &entry : std::filesystem::recursive_directory_iterator(comp.srcDir(), ec)) {
            if (!ec && entry.is_regular_file(ec) && entry.path().extension() == ".stride") {
              deps.insert(entry.path().generic_string());
            }
          }
        }
        if (std::filesystem::exists(comp.hardwareDir(), ec)) {
          for (const auto &entry : std::filesystem::recursive_directory_iterator(comp.hardwareDir(), ec)) {
            if (!ec && entry.is_regular_file(ec) && entry.path().extension() == ".stride") {
              deps.insert(entry.path().generic_string());
            }
          }
        }
      }
      std::string primaryTarget = !opts.outputFile.empty() ? opts.outputFile : opts.headerFile;
      std::ofstream df(dp, std::ios::trunc);
      if (!df) {
        err << "stridec: error: failed to write depfile '" << depPath << "'\n";
        return 1;
      }
      df << escapeMakePath(primaryTarget) << ":";
      for (const auto &d : deps) {
        if (!d.empty()) {
          df << " \\\n  " << escapeMakePath(d);
        }
      }
      df << "\n";
    }
  }

  if (opts.verbose) {
    out << "Stride compilation completed successfully.\n";
  }

  return 0;
}

} // namespace strd
