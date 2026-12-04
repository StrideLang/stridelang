#ifndef STRIDEC_DESKTOP_PROJECT_HPP
#define STRIDEC_DESKTOP_PROJECT_HPP

#include <filesystem>
#include <ostream>
#include <string>

namespace strd {

class StrideEnvironment;

// A CMake project for a desktop program, which builds with plain CMake
// without Stride installed:
//
//   <dir>/CMakeLists.txt
//   <dir>/main.cpp            (an executable; written once, then yours)
//   <dir>/README.md
//   <dir>/generated/<name>.obj|.o, <name>.h, manifest.json
//   <dir>/runtime/            (StrideRuntime, the domain table header, and
//                              the host runtime and drivers the program uses)
//
// Only the drivers of the domains the program uses are copied in, and only
// the native libraries their resources name are fetched (FetchContent).
struct DesktopProjectOptions {
  std::filesystem::path projectDir;
  std::string name;      // the program's name: targets and file names
  std::string strideRoot;
  std::string framework; // its directory under strideroot/frameworks
  std::string frameworkVersion = "1.0";
  bool library = false;  // a static library without main() or drivers
  bool verbose = false;
};

// After env.generateIr. Adds the domain table to the program if it has none.
bool writeDesktopProject(StrideEnvironment &env,
                         const DesktopProjectOptions &options,
                         std::ostream &out, std::ostream &err);

// The framework desktop programs use
const char *desktopFrameworkName();

// CMake to build projects with: $STRIDE_CMAKE, else cmake on PATH. Empty
// when there is none.
std::string findCMake();

// Configures (once) and builds a project written by writeDesktopProject in
// <dir>/build, then runs its executable with this console until it exits or
// Ctrl+C stops it. Returns the program's exit code, or -1 when it could not
// be built.
int runDesktopProject(const std::filesystem::path &projectDir,
                      const std::string &name, const std::string &cmake,
                      bool verbose, std::ostream &out, std::ostream &err);

} // namespace strd

#endif // STRIDEC_DESKTOP_PROJECT_HPP
