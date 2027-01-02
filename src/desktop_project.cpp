#include "stridec/desktop_project.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>

#include "stride/stridegen/resourceprovider.hpp"
#include "stride/stridegen/resourceresolver.hpp"
#include "stride/stridejit/strideenvironment.hpp"

#ifdef STRIDEC_EMBEDDED_RUNTIME
#include "stridec/embedded_runtime.hpp"
#endif

#include <cstdlib>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#endif

namespace strd {

const char *desktopFrameworkName() { return "Desktop"; }

namespace {

namespace fs = std::filesystem;

bool writeText(const fs::path &path, const std::string &text,
               std::ostream &err) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  std::ofstream file(path, std::ios::binary);
  file << text;
  if (!file) {
    err << "stride: error: could not write " << path.string() << "\n";
    return false;
  }
  return true;
}

// A CMake identifier from a program name: letters, digits and _
std::string targetName(const std::string &name) {
  std::string out;
  for (char c : name) {
    out += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
  }
  if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) {
    out = "stride_" + out;
  }
  return out;
}

std::string lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return text;
}

std::string upper(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::toupper(c); });
  return text;
}

std::string number(double value) {
  if (std::isnan(value)) {
    return "";
  }
  std::ostringstream ss;
  ss << value;
  return ss.str();
}

// The directory holding a library's CMakeLists.txt: dir itself, or the one
// directory an archive unpacked into it (rtaudio-6.0.1/)
fs::path nativeSourceDir(const fs::path &dir) {
  std::error_code ec;
  if (fs::is_regular_file(dir / "CMakeLists.txt", ec)) {
    return dir;
  }
  if (!fs::is_directory(dir, ec)) {
    return {};
  }
  for (const auto &entry : fs::directory_iterator(dir, ec)) {
    if (entry.is_directory(ec) &&
        fs::is_regular_file(entry.path() / "CMakeLists.txt", ec)) {
      return entry.path();
    }
  }
  return {};
}

// A native library, downloaded once (the "archive" provider of
// tools/Providers.stride, checked against its sha256) into
// <strideroot>/local/native/<name>-<version>. Returns its source directory,
// or empty when it could not be fetched: CMake then downloads it itself.
fs::path provisionNative(const ResourcePlan::NativeDependency &native,
                         const std::string &strideRoot, std::ostream &out,
                         std::ostream &err) {
  if (strideRoot.empty() || native.url.empty()) {
    return {};
  }
  const fs::path dest = fs::path(strideRoot) / "local" / "native" /
                        (native.name + "-" + native.packageVersion);
  if (auto source = nativeSourceDir(dest); !source.empty()) {
    return source;
  }
  ProviderRegistry registry;
  registry.loadFromStrideRoot(strideRoot);
  auto provider = registry.selectProvider("archive");
  if (!provider) {
    err << "stride: warning: no archive download provider (curl) on this "
           "host; CMake will download "
        << native.name << " when it configures the project\n";
    return {};
  }
  // Unpacked beside its final place, then renamed: an interrupted download
  // never looks complete
  fs::path partial = dest;
  partial += ".partial";
  std::error_code ec;
  fs::remove_all(partial, ec);
  fs::create_directories(partial, ec);
  if (ec) {
    err << "stride: warning: cannot write " << partial.string() << " ("
        << ec.message() << "); CMake will download " << native.name << "\n";
    return {};
  }
  out << "Downloading " << native.name << " " << native.packageVersion
      << " into " << dest.string() << "\n";
  out.flush();
  RequirementSpec spec;
  spec.kind = RequirementKind::Component;
  spec.name = native.name;
  spec.version = native.packageVersion;
  spec.archiveUrl = native.url;
  spec.sha256 = native.sha256;
  std::string error;
  if (!provider->provision(spec, partial.generic_string(), error)) {
    fs::remove_all(partial, ec);
    err << "stride: warning: " << error << "; CMake will download "
        << native.name << " when it configures the project\n";
    return {};
  }
  fs::rename(partial, dest, ec);
  if (ec) {
    fs::remove_all(partial, ec);
    return {};
  }
  return nativeSourceDir(dest);
}

// The StrideRuntime sources a project compiles (C and C++ files of the
// embedded runtime), relative to runtime/
std::vector<std::string> writeStrideRuntime(const fs::path &runtimeDir,
                                            std::ostream &err, bool &ok) {
  std::vector<std::string> sources;
  ok = true;
#ifdef STRIDEC_EMBEDDED_RUNTIME
  for (const auto &file : kDesktopRuntimeFiles) {
    const fs::path path = runtimeDir / file.path;
    std::string text(reinterpret_cast<const char *>(file.data),
                     static_cast<size_t>(file.size));
    if (!writeText(path, text, err)) {
      ok = false;
      return sources;
    }
    const std::string ext = path.extension().string();
    if (ext == ".c" || ext == ".cpp") {
      sources.push_back(file.path);
    }
  }
#else
  (void)runtimeDir;
  err << "stride: error: this stride was built without the embedded runtime; "
         "it cannot write desktop projects\n";
  ok = false;
#endif
  return sources;
}

} // namespace

bool writeDesktopProject(StrideEnvironment &env,
                         const DesktopProjectOptions &options,
                         std::ostream &out, std::ostream &err) {
  const fs::path dir = options.projectDir;
  const std::string target = targetName(options.name);
#ifdef _WIN32
  const std::string objectName = target + ".obj";
#else
  const std::string objectName = target + ".o";
#endif
  std::error_code ec;
  fs::create_directories(dir / "generated", ec);
  fs::create_directories(dir / "runtime", ec);

  if (!env.emitDomainTable()) {
    err << "stride: error: could not add the domain table to the program\n";
    return false;
  }
  const ResourcePlan plan = env.resourcePlan();
  const auto natives = plan.natives();
  const auto domains = env.programDomains();

  // The program
  if (!env.emitObjectFile((dir / "generated" / objectName).string())) {
    err << "stride: error: failed to emit the program's object file\n";
    return false;
  }
  if (!writeText(dir / "generated" / (target + ".h"),
                 env.generateCHeaderString(), err) ||
      !writeText(dir / "generated" / "manifest.json", env.programManifest(),
                 err)) {
    return false;
  }

  // The runtime: StrideRuntime, then the host runtime and the drivers the
  // program's domains use
  bool ok = false;
  std::vector<std::string> runtimeSources =
      writeStrideRuntime(dir / "runtime", err, ok);
  if (!ok) {
    return false;
  }
  const fs::path frameworkDir = fs::path(options.strideRoot) / "frameworks" /
                                options.framework / options.frameworkVersion;
  std::vector<std::string> hostFiles = {"runtime/stride_host.h",
                                        "runtime/stride_host.cpp"};
  std::vector<std::string> driverSources;
  for (const auto &source : plan.runtimeSources) {
    hostFiles.push_back(source);
    driverSources.push_back(fs::path(source).filename().string());
  }
  for (const auto &file : hostFiles) {
    const fs::path from = frameworkDir / file;
    const fs::path to = dir / "runtime" / fs::path(file).filename();
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      err << "stride: error: could not copy " << from.string() << ": "
          << ec.message() << "\n";
      return false;
    }
  }

  // Native libraries, fetched once into strideroot/local/native
  std::map<std::string, fs::path> localSources;
  for (const auto &native : natives) {
    localSources[native.name] =
        provisionNative(native, options.strideRoot, out, err);
  }

  // CMakeLists.txt (rewritten each build)
  std::ostringstream cm;
  cm << "# Generated by 'stride build' from " << env.getPrimarySourcePath()
     << ".\n"
     << "# Rewritten on each build; "
     << (options.library ? "" : "main.cpp is yours to edit. ")
     << "See README.md.\n"
     << "cmake_minimum_required(VERSION 3.16)\n"
     << "project(" << target << " LANGUAGES C CXX)\n\n"
     << "set(CMAKE_CXX_STANDARD 17)\n"
     << "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n\n";
  const std::string withDrivers = upper(target) + "_WITH_DRIVERS";
  if (options.library) {
    cm << "# The host runtime and the drivers of the program's domains, for "
          "an\n# application that lets the runtime run the domains\n"
       << "option(" << withDrivers << " \"Build " << target
       << "_host (stride_host.h and drivers)\" OFF)\n\n";
  }
  auto nativeBlock = [&]() {
    if (natives.empty()) {
      return;
    }
    cm << "include(FetchContent)\n"
       << "if(POLICY CMP0135)\n  cmake_policy(SET CMP0135 NEW)\nendif()\n";
    for (const auto &native : natives) {
      const std::string fc = lower(native.name);
      cm << "\n# " << native.name << " " << native.packageVersion;
      if (!native.license.empty()) {
        cm << " (" << native.license << ")";
      }
      cm << ". To build offline, pass\n# -DFETCHCONTENT_SOURCE_DIR_"
         << upper(fc) << "=<its source directory>.\n";
      const fs::path &local = localSources[native.name];
      if (!local.empty()) {
        // The copy stride downloaded once; elsewhere CMake downloads it
        cm << "set(_stride_" << fc << "_local \"" << local.generic_string()
           << "\")\n"
           << "if(NOT FETCHCONTENT_SOURCE_DIR_" << upper(fc)
           << " AND EXISTS \"${_stride_" << fc
           << "_local}/CMakeLists.txt\")\n"
           << "  set(FETCHCONTENT_SOURCE_DIR_" << upper(fc)
           << " \"${_stride_" << fc << "_local}\")\n"
           << "endif()\n";
      }
      for (const auto &option : native.cmakeOptions) {
        auto eq = option.find('=');
        if (eq == std::string::npos) {
          continue;
        }
        cm << "set(" << option.substr(0, eq) << " " << option.substr(eq + 1)
           << " CACHE INTERNAL \"\")\n";
      }
      cm << "FetchContent_Declare(" << fc << "\n  URL " << native.url << "\n";
      if (!native.sha256.empty()) {
        cm << "  URL_HASH SHA256=" << native.sha256 << "\n";
      }
      cm << ")\nFetchContent_MakeAvailable(" << fc << ")\n";
    }
    cm << "\n";
  };

  cm << "find_package(Threads REQUIRED)\n\n";
  cm << "set(STRIDE_PROGRAM_OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/generated/"
     << objectName << ")\n"
     << "set_source_files_properties(${STRIDE_PROGRAM_OBJECT} PROPERTIES\n"
     << "  EXTERNAL_OBJECT TRUE)\n\n";
  auto listSources = [&](const std::vector<std::string> &sources) {
    for (const auto &source : sources) {
      cm << "  runtime/" << source << "\n";
    }
  };
  auto linkNatives = [&](const std::string &tgt, const char *scope) {
    cm << "target_link_libraries(" << tgt << " " << scope
       << " Threads::Threads";
    for (const auto &native : natives) {
      cm << " " << native.cmakeTarget;
    }
    cm << ")\n";
  };
  auto msvcFlags = [&](const std::string &tgt) {
    cm << "if(MSVC)\n  target_compile_definitions(" << tgt
       << " PRIVATE _CRT_SECURE_NO_WARNINGS)\nendif()\n";
  };

  if (!options.library) {
    nativeBlock();
    cm << "add_executable(" << target << "\n  main.cpp\n"
       << "  runtime/stride_host.cpp\n";
    listSources(driverSources);
    listSources(runtimeSources);
    cm << "  ${STRIDE_PROGRAM_OBJECT}\n)\n"
       << "target_include_directories(" << target
       << " PRIVATE generated runtime)\n";
    linkNatives(target, "PRIVATE");
    msvcFlags(target);
  } else {
    cm << "add_library(" << target << " STATIC\n";
    listSources(runtimeSources);
    cm << "  ${STRIDE_PROGRAM_OBJECT}\n)\n"
       << "target_include_directories(" << target
       << " PUBLIC generated runtime)\n"
       << "target_link_libraries(" << target << " PUBLIC Threads::Threads)\n";
    msvcFlags(target);
    cm << "\nif(" << withDrivers << ")\n";
    std::ostringstream inner;
    std::swap(inner, cm);
    nativeBlock();
    // OBJECT, not STATIC: drivers register themselves from static
    // initializers, which a linker drops from an archive nothing refers to
    cm << "add_library(" << target << "_host OBJECT\n"
       << "  runtime/stride_host.cpp\n";
    listSources(driverSources);
    cm << ")\n"
       << "target_link_libraries(" << target << "_host PUBLIC " << target
       << ")\n";
    linkNatives(target + "_host", "PUBLIC");
    std::string body = cm.str();
    std::swap(inner, cm);
    // indent the optional part
    std::istringstream lines(body);
    for (std::string line; std::getline(lines, line);) {
      cm << (line.empty() ? "" : "  ") << line << "\n";
    }
    cm << "endif()\n";
  }
  if (!writeText(dir / "CMakeLists.txt", cm.str(), err)) {
    return false;
  }

  // main.cpp: written once, then the user's
  if (!options.library && !fs::exists(dir / "main.cpp")) {
    std::ostringstream mc;
    mc << "// " << target << ": runs the Stride program "
       << fs::path(env.getPrimarySourcePath()).filename().string() << ".\n"
       << "// Written once by 'stride build' and then yours: later builds "
          "leave it alone.\n\n"
       << "#include <cstdio>\n\n"
       << "#include \"" << target << ".h\"\n"
       << "#include \"stride_host.h\"\n\n"
       << "int main() {\n"
       << "  // Ctrl+C makes stride_host_run_main() return\n"
       << "  stride_host_install_signal_handlers();\n\n"
       << "  // Initializes every domain and starts each with its driver\n"
       << "  if (stride_host_start(stride_program_domains,\n"
       << "                        stride_program_domain_count) != "
          "STRIDE_HOST_OK) {\n"
       << "    std::fprintf(stderr, \"Some domains could not start.\\n\");\n"
       << "  }\n\n"
       << "  // The domains run now. stride_host_domain_stop(), _configure() "
          "and\n"
       << "  // _start() change them; stride_host_domain_index(\"Name\") finds "
          "one.\n\n"
       << "  std::printf(\"Running. Press Ctrl+C to stop.\\n\");\n"
       << "  stride_host_run_main(); // the main-thread domain, until Ctrl+C\n"
       << "  stride_host_stop();\n"
       << "  return 0;\n"
       << "}\n";
    if (!writeText(dir / "main.cpp", mc.str(), err)) {
      return false;
    }
  }

  // README.md (rewritten each build)
  std::ostringstream rd;
  rd << "# " << target << "\n\n"
     << "Generated by `stride build` from `"
     << fs::path(env.getPrimarySourcePath()).filename().string()
     << "`. It builds with CMake alone; Stride is not needed.\n\n"
     << "```\ncmake -S . -B build\ncmake --build build --config Release\n```\n\n";
  if (options.library) {
    rd << "This is a static library, `" << target
       << "`. Link it and call the domains' functions\n"
       << "(`generated/" << target
       << ".h`), or walk `stride_program_domains` (`runtime/stride_domain_table.h`).\n"
       << "With `-D" << withDrivers << "=ON`, `" << target
       << "_host` also has the host runtime (`runtime/stride_host.h`)\n"
       << "and the drivers below, which run the domains for you.\n\n";
  } else {
    rd << "`main.cpp` is yours: later builds leave it alone. `CMakeLists.txt`, "
          "`generated/` and\n`runtime/` are rewritten on each build.\n\n";
  }
  rd << "## Domains\n\n| Domain | Runs on | Default rate |\n|---|---|---|\n";
  for (const auto &domain : domains) {
    std::string rate = domain.rate < 0     ? "once"
                       : domain.rate == 0  ? "as fast as possible"
                       : std::isnan(domain.rate) ? "when triggered"
                                                 : number(domain.rate) + " Hz";
    rd << "| " << domain.name << " | "
       << (domain.driver.empty() ? "the application" : domain.driver) << " | "
       << rate << " |\n";
  }
  bool anySettings = false;
  for (const auto &entry : plan.runtimeSettings) {
    // Not structured bindings: a lambda can't capture those before C++20
    const auto &domain = entry.first;
    const auto &settings = entry.second;
    if (settings.empty() ||
        std::none_of(domains.begin(), domains.end(),
                     [&](const auto &d) { return d.name == domain; })) {
      continue;
    }
    if (!anySettings) {
      rd << "\n## Settings\n\n"
         << "`stride_host_domain_configure(domain, \"<setting>\", value)` "
            "changes one;\nthe domain uses it the next time it starts.\n\n"
         << "| Domain | Setting | Default | Range |\n|---|---|---|---|\n";
      anySettings = true;
    }
    for (const auto &setting : settings) {
      std::string range;
      if (!setting.possibleValues.empty()) {
        for (size_t i = 0; i < setting.possibleValues.size(); ++i) {
          range += (i ? ", " : "") + number(setting.possibleValues[i]);
        }
      } else if (!std::isnan(setting.minimum) || !std::isnan(setting.maximum)) {
        range = number(setting.minimum) + " to " + number(setting.maximum);
      }
      rd << "| " << domain << " | `" << setting.name << "` (" << setting.label
         << ") | " << number(setting.defaultValue) << " | " << range << " |\n";
    }
  }
  if (!natives.empty()) {
    rd << "\n## Dependencies\n\nStride downloads each of these once, into "
          "`strideroot/local/native/`, and\nthe project uses that copy. "
          "Where that copy is missing (another computer), CMake\ndownloads "
          "them when it configures the project (FetchContent). To build "
          "offline,\ndownload them yourself and pass "
          "`-DFETCHCONTENT_SOURCE_DIR_<NAME>=<dir>`.\n\n";
    for (const auto &native : natives) {
      rd << "- **" << native.name << " " << native.packageVersion << "**";
      if (!native.license.empty()) {
        rd << ", " << native.license;
      }
      rd << ": " << native.url;
      if (!native.homepage.empty()) {
        rd << " (" << native.homepage << ")";
      }
      rd << "\n";
    }
  }
  if (!writeText(dir / "README.md", rd.str(), err)) {
    return false;
  }

  out << "Wrote desktop project: " << dir.string() << "\n";
  if (options.verbose) {
    for (const auto &domain : domains) {
      out << "  " << domain.name << ": "
          << (domain.driver.empty() ? "stepped by the application"
                                    : domain.driver)
          << "\n";
    }
  }
  return true;
}

std::string findCMake() {
  if (const char *env = std::getenv("STRIDE_CMAKE"); env && *env) {
    return env;
  }
  const char *path = std::getenv("PATH");
  if (!path) {
    return {};
  }
#ifdef _WIN32
  const char separator = ';';
  const char *exeName = "cmake.exe";
#else
  const char separator = ':';
  const char *exeName = "cmake";
#endif
  std::string dirs(path);
  size_t start = 0;
  while (start <= dirs.size()) {
    size_t end = dirs.find(separator, start);
    if (end == std::string::npos) {
      end = dirs.size();
    }
    std::string entry = dirs.substr(start, end - start);
    if (!entry.empty()) {
      std::error_code ec;
      fs::path candidate = fs::path(entry) / exeName;
      if (fs::is_regular_file(candidate, ec)) {
        return candidate.string();
      }
    }
    start = end + 1;
  }
  return {};
}

namespace {

std::string quoted(const std::string &text) { return "\"" + text + "\""; }

// Runs a command line with this console; its exit code
int runCommand(const std::string &command, bool verbose, std::ostream &out) {
  if (verbose) {
    out << "> " << command << "\n";
  }
  out.flush();
#ifdef _WIN32
  // cmd /c drops the outermost quotes
  const int status = std::system(("\"" + command + "\"").c_str());
  return status;
#else
  const int status = std::system(command.c_str());
  if (status != -1 && WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return status;
#endif
}

} // namespace

int runDesktopProject(const fs::path &projectDir, const std::string &name,
                      const std::string &cmake, bool verbose,
                      std::ostream &out, std::ostream &err) {
  const std::string target = targetName(name);
  const fs::path buildDir = projectDir / "build";
  std::error_code ec;
  if (!fs::exists(buildDir / "CMakeCache.txt", ec)) {
    out << "Configuring " << projectDir.string() << "\n";
    if (runCommand(quoted(cmake) + " -S " + quoted(projectDir.string()) +
                       " -B " + quoted(buildDir.string()) +
                       " --no-warn-unused-cli -DCMAKE_BUILD_TYPE=Release",
                   verbose, out) != 0) {
      err << "stride: error: CMake could not configure "
          << projectDir.string() << "\n";
      return -1;
    }
  }
  if (runCommand(quoted(cmake) + " --build " + quoted(buildDir.string()) +
                     " --config Release",
                 verbose, out) != 0) {
    err << "stride: error: the desktop project did not build\n";
    return -1;
  }
#ifdef _WIN32
  const std::string exeName = target + ".exe";
#else
  const std::string exeName = target;
#endif
  fs::path exe;
  for (const fs::path &candidate :
       {buildDir / exeName, buildDir / "Release" / exeName}) {
    if (fs::is_regular_file(candidate, ec)) {
      exe = candidate;
      break;
    }
  }
  if (exe.empty()) {
    err << "stride: error: no " << exeName << " in " << buildDir.string()
        << "\n";
    return -1;
  }
  out << "Running " << exe.string() << "\n";
  out.flush();
  // Ctrl+C goes to the program, which stops cleanly; stride waits for it
#ifdef _WIN32
  SetConsoleCtrlHandler(nullptr, TRUE);
  const int status = runCommand(quoted(exe.string()), false, out);
  SetConsoleCtrlHandler(nullptr, FALSE);
#else
  auto previous = std::signal(SIGINT, SIG_IGN);
  const int status = runCommand(quoted(exe.string()), false, out);
  std::signal(SIGINT, previous);
#endif
  return status;
}

} // namespace strd
