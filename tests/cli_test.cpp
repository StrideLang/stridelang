#include "gtest/gtest.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "stridec/driver.hpp"
#include "stridec/board_builder.hpp"
#include "stridec/stm32_board.hpp"
#include "stride/stridegen/coderesolver.hpp"
#include "stride/stridegen/hardwareresolver.hpp"
#include "stride/stridejit/strideenvironment.hpp"
#include "stride/utils/astfunctions.h"

namespace {

std::string readFileContent(const std::string &path) {
  std::ifstream file(path);
  if (!file)
    return "";
  std::string content((std::istreambuf_iterator<char>(file)),
                      std::istreambuf_iterator<char>());
  file.close();
  return content;
}

bool checkArMagic(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return false;
  char magic[8] = {0};
  f.read(magic, 8);
  f.close();
  return std::string(magic, 8) == "!<arch>\n";
}

} // namespace

class StridecDriverTest : public ::testing::Test {
protected:
  std::stringstream out;
  std::stringstream err;

  void SetUp() override {
    out.str("");
    out.clear();
    err.str("");
    err.clear();
  }
};

TEST_F(StridecDriverTest, HelpFlagsReturnSuccess) {
  // Empty arguments display help
  EXPECT_EQ(strd::runStridec({}, out, err), 0);
  EXPECT_NE(out.str().find("Stride Compiler (stridec)"), std::string::npos);

  out.str("");
  EXPECT_EQ(strd::runStridec({"-h"}, out, err), 0);
  EXPECT_NE(out.str().find("Usage:"), std::string::npos);

  out.str("");
  EXPECT_EQ(strd::runStridec({"--help"}, out, err), 0);
  EXPECT_NE(out.str().find("Usage:"), std::string::npos);

  out.str("");
  EXPECT_EQ(strd::runStridec({"-help"}, out, err), 0);
  EXPECT_NE(out.str().find("Usage:"), std::string::npos);
}

TEST_F(StridecDriverTest, VersionFlagsReturnSuccess) {
  EXPECT_EQ(strd::runStridec({"--version"}, out, err), 0);
  EXPECT_NE(out.str().find("stridec version"), std::string::npos);

  out.str("");
  EXPECT_EQ(strd::runStridec({"-version"}, out, err), 0);
  EXPECT_NE(out.str().find("stridec version"), std::string::npos);

  out.str("");
  EXPECT_EQ(strd::runStridec({"-v"}, out, err), 0);
  EXPECT_NE(out.str().find("stridec version"), std::string::npos);
}

TEST_F(StridecDriverTest, MissingInputFileReturnsError) {
  EXPECT_EQ(strd::runStridec({"-o", "output.o"}, out, err), 1);
  EXPECT_NE(err.str().find("no input files"), std::string::npos);
}

TEST_F(StridecDriverTest, MissingOutputOptionsReturnsError) {
  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  EXPECT_EQ(strd::runStridec({inputFile}, out, err), 1);
  EXPECT_NE(err.str().find("no output specified"), std::string::npos);
}

TEST_F(StridecDriverTest, NonExistentInputFileReturnsError) {
  EXPECT_EQ(
      strd::runStridec({"non_existent_file.stride", "-o", "out.o"}, out, err),
      1);
  EXPECT_NE(err.str().find("no such file or directory"), std::string::npos);
}

TEST_F(StridecDriverTest, UnknownOptionReturnsError) {
  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  EXPECT_EQ(strd::runStridec(
                {"--non-existent-option", inputFile, "-o", "out.o"}, out, err),
            1);
  EXPECT_NE(err.str().find("unknown command-line option"), std::string::npos);
}

// Firmware is built only by 'stride build' and uploaded only by 'stride flash';
// stridec points there instead.
TEST_F(StridecDriverTest, FirmwareOptionsPointToStrideFlash) {
  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  for (const std::vector<std::string> &args :
       std::vector<std::vector<std::string>>{
           {inputFile, "--flash"},
           {inputFile, "--upload"},
           {inputFile, "-o", "out.o", "--port=COM3"},
           {inputFile, "-o", "out.o", "-P", "COM3"}}) {
    out.str("");
    err.str("");
    EXPECT_EQ(strd::runStridec(args, out, err), 1) << args.back();
    EXPECT_NE(err.str().find("use 'stride flash"), std::string::npos)
        << err.str();
  }
}

TEST_F(StridecDriverTest, FirmwareOutputPointsToStrideBuild) {
  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  for (const std::string &output : {"blinky.hex", "blinky.elf"}) {
    out.str("");
    err.str("");
    EXPECT_EQ(strd::runStridec({inputFile, "-o", output}, out, err), 1);
    EXPECT_NE(err.str().find("use 'stride build"), std::string::npos)
        << err.str();
  }
  out.str("");
  err.str("");
  EXPECT_EQ(strd::runStridec({"-c", inputFile, "-o", "blinky.hex"}, out, err), 1);
  EXPECT_NE(err.str().find("use 'stride build"), std::string::npos);
}

TEST_F(StridecDriverTest, BoardBuildHelpListsPortOnlyForFlash) {
  EXPECT_EQ(strd::runBoardBuild({"--help"}, "", true, out, err), 0);
  EXPECT_NE(out.str().find("stride flash"), std::string::npos);
  EXPECT_NE(out.str().find("--port"), std::string::npos);
  EXPECT_NE(out.str().find("--strict"), std::string::npos);
  EXPECT_NE(out.str().find("--no-validate"), std::string::npos);
  EXPECT_NE(out.str().find("--no-bounds-check"), std::string::npos);
  out.str("");
  EXPECT_EQ(strd::runBoardBuild({"--help"}, "", false, out, err), 0);
  EXPECT_NE(out.str().find("stride build"), std::string::npos);
  EXPECT_EQ(out.str().find("--port"), std::string::npos);
}

TEST_F(StridecDriverTest, BoardBuildRejectsUploadFlagsAndPortOnBuild) {
  EXPECT_EQ(strd::runBoardBuild({"x.stride", "--upload"}, "", false, out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);
  err.str("");
  EXPECT_EQ(strd::runBoardBuild({"x.stride", "--flash"}, "", true, out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);
  err.str("");
  EXPECT_EQ(strd::runBoardBuild({"x.stride", "--port=COM3"}, "", false, out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);
}

TEST_F(StridecDriverTest, BoardBuildRejectsBadArguments) {
  EXPECT_EQ(strd::runBoardBuild({"a.stride", "b.stride"}, "", false, out, err), 1);
  EXPECT_NE(err.str().find("takes one .stride file"), std::string::npos);
  err.str("");
  EXPECT_EQ(strd::runBoardBuild({"a.stride", "-g"}, "", false, out, err), 1);
  EXPECT_NE(err.str().find("unknown option '-g'"), std::string::npos);
  err.str("");
  EXPECT_EQ(strd::runBoardBuild({"a.stride", "-o"}, "", false, out, err), 1);
  EXPECT_NE(err.str().find("requires a value"), std::string::npos);
  err.str("");
  EXPECT_EQ(strd::runBoardBuild({"-v"}, "", true, out, err), 1);
  EXPECT_NE(err.str().find("no input file"), std::string::npos);
}

TEST_F(StridecDriverTest, EmptyArgumentsAreIgnored) {
  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stridec_empty_arg_test";
  std::filesystem::create_directories(tempDir, ec);
  std::string objPath = (tempDir / "sensor.o").string();
  std::string headerPath = (tempDir / "sensor.h").string();

  std::vector<std::string> args = {
      "", "-c", "", inputFile, "", "-o", objPath, "", "--emit-header=" + headerPath, ""};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);
  EXPECT_TRUE(std::filesystem::exists(objPath));
  EXPECT_TRUE(std::filesystem::exists(headerPath));

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, CommandLineOptionParserVariations) {
  strd::StridecOptions opts;
  std::string errorMsg;

  std::vector<std::string> args = {"-c",
                                   "--target=thumbv6m-none-eabi",
                                   "-mcpu=cortex-m0plus",
                                   "-mcmodel=small",
                                   "-fPIC",
                                   "-femit-all-functions",
                                   "-I/custom/include",
                                   "-isystem",
                                   "/system/include",
                                   "--domain=SensorDSP",
                                   "--emit-arduino-lib=/custom/arduino/lib",
                                   "--arduino-name=MySensorLib",
                                   "--arduino-arch=arm",
                                   "--arduino-mcu=cortex-m0plus,cortex-m4",
                                   "--arduino-author=StrideTeam",
                                   "--arduino-version=2.1.0",
                                   "-o",
                                   "build/sensor.o",
                                   "--emit-header=build/sensor.h",
                                   "input1.stride",
                                   "input2.stride"};

  ASSERT_TRUE(strd::parseCommandLine(args, opts, errorMsg));
  EXPECT_EQ(opts.targetTriple, "thumbv6m-none-eabi");
  EXPECT_EQ(opts.targetCPU, "cortex-m0plus");
  EXPECT_EQ(opts.codeModel, "small");
  EXPECT_EQ(opts.relocModel, "pic");
  EXPECT_TRUE(opts.emitAllFunctions);
  EXPECT_EQ(opts.domainName, "SensorDSP");
  EXPECT_EQ(opts.arduinoLibDir, "/custom/arduino/lib");
  EXPECT_EQ(opts.arduinoLibName, "MySensorLib");
  EXPECT_EQ(opts.arduinoLibArch, "arm");
  EXPECT_EQ(opts.arduinoLibMcu, "cortex-m0plus,cortex-m4");
  EXPECT_EQ(opts.arduinoAuthor, "StrideTeam");
  EXPECT_EQ(opts.arduinoVersion, "2.1.0");
  EXPECT_EQ(opts.outputFile, "build/sensor.o");
  EXPECT_EQ(opts.headerFile, "build/sensor.h");
  ASSERT_EQ(opts.inputFiles.size(), 2u);
  EXPECT_EQ(opts.inputFiles[0], "input1.stride");
  EXPECT_EQ(opts.inputFiles[1], "input2.stride");
  ASSERT_EQ(opts.includeDirs.size(), 2u);
  EXPECT_EQ(opts.includeDirs[0], "/custom/include");
  EXPECT_EQ(opts.includeDirs[1], "/system/include");
}

TEST_F(StridecDriverTest, ComponentAndSecurityFlagsParseCorrectly) {
  strd::StridecOptions opts;
  std::string errorMsg;

  std::vector<std::string> args = {
      "-c",
      "-L/opt/stride/components",
      "--lib-path=/home/user/components",
      "--component=acme_dsp@1.2.0",
      "--manifest=Component.stride",
      "--env=.stride_env",
      "--allow-native",
      "--allow-system-libs",
      "--allow-system-lib=fftw3",
      "--verify-sig",
      "--keyring=/etc/stride/keys",
      "--deny-warnings",
      "--allow-hardware-override",
      "-o",
      "out.o",
      "main.stride"};

  ASSERT_TRUE(strd::parseCommandLine(args, opts, errorMsg)) << errorMsg;
  ASSERT_EQ(opts.libPaths.size(), 2u);
  EXPECT_EQ(opts.libPaths[0], "/opt/stride/components");
  EXPECT_EQ(opts.libPaths[1], "/home/user/components");
  ASSERT_EQ(opts.components.size(), 1u);
  EXPECT_EQ(opts.components[0], "acme_dsp@1.2.0");
  EXPECT_EQ(opts.manifestPath, "Component.stride");
  EXPECT_EQ(opts.envDir, ".stride_env");
  EXPECT_TRUE(opts.allowNative);
  EXPECT_FALSE(opts.noNative);
  EXPECT_TRUE(opts.allowSystemLibs);
  ASSERT_EQ(opts.allowedSystemLibs.size(), 1u);
  EXPECT_EQ(opts.allowedSystemLibs[0], "fftw3");
  EXPECT_TRUE(opts.verifySig);
  EXPECT_FALSE(opts.trustUnsigned);
  EXPECT_EQ(opts.keyringPath, "/etc/stride/keys");
  EXPECT_TRUE(opts.denyWarnings);
  EXPECT_TRUE(opts.allowHardwareOverride);
}

TEST_F(StridecDriverTest, EndToEndDriverExecution) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_cli_test";
  std::filesystem::create_directories(tempDir);

  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  std::string objPath = (tempDir / "sensor.o").string();
  std::string headerPath = (tempDir / "sensor.h").string();

  std::vector<std::string> args = {"-c",
                                   inputFile,
                                   "-o",
                                   objPath,
                                   "--emit-header=" + headerPath,
                                   "--target=thumbv6m-none-eabi",
                                   "-mcpu=cortex-m0plus",
                                   "-v"};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);
  EXPECT_TRUE(std::filesystem::exists(objPath));
  EXPECT_GT(std::filesystem::file_size(objPath), 0);
  EXPECT_TRUE(std::filesystem::exists(headerPath));
  EXPECT_GT(std::filesystem::file_size(headerPath), 0);

  std::filesystem::remove_all(tempDir);
}

// stride compile runs the CodeValidator after resolving: a reset trigger
// that doesn't exist (which code generation would silently drop) is an
// error, unless --no-validate is passed.
TEST_F(StridecDriverTest, ValidatesProgramUnlessNoValidate) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_validate_test";
  std::filesystem::create_directories(tempDir);
  std::string inputFile = (tempDir / "dangling_reset.stride").string();
  {
    std::ofstream program(inputFile);
    program << "signal Count { default: 0 type: Int reset: Missing }\n\n"
            << "Count + 1 >> Count;\n";
  }
  std::string objPath = (tempDir / "out.o").string();

  EXPECT_EQ(strd::runStridec({"-c", inputFile, "-o", objPath}, out, err), 1);
  EXPECT_FALSE(std::filesystem::exists(objPath));

  out.str("");
  err.str("");
  EXPECT_EQ(strd::runStridec({"-c", inputFile, "-o", objPath, "--no-validate"},
                             out, err),
            0)
      << err.str();
  EXPECT_TRUE(std::filesystem::exists(objPath));

  std::filesystem::remove_all(tempDir);
}

TEST_F(StridecDriverTest, HelpAndCompileAcceptNoBoundsCheck) {
  EXPECT_EQ(strd::runStridec({"--help"}, out, err), 0);
  EXPECT_NE(out.str().find("--no-bounds-check"), std::string::npos);

  out.str("");
  err.str("");
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_bounds_check_test";
  std::filesystem::create_directories(tempDir);
  std::string inputFile = (tempDir / "dyn_array.stride").string();
  {
    std::ofstream program(inputFile);
    program << "signal Arr[4] { default: [1, 2, 3, 4] type: Int }\n"
            << "signal Idx { default: 0 type: Int }\n"
            << "signal Out { default: 0 type: Int }\n"
            << "Arr[Idx] >> Out;\n";
  }
  std::string objPath = (tempDir / "out.o").string();

  EXPECT_EQ(strd::runStridec({"-c", inputFile, "-o", objPath,
                              "--no-bounds-check"},
                             out, err),
            0)
      << err.str();
  EXPECT_TRUE(std::filesystem::exists(objPath));

  std::filesystem::remove_all(tempDir);
}

TEST_F(StridecDriverTest, MultiFileUnifiedCompilation) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_multi_file_test";
  std::filesystem::create_directories(tempDir);

  std::string file1 = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  std::string file2 = STRIDELANG_TESTS_SOURCE_DIR "math_utils.stride";
  std::string objPath = (tempDir / "unified_output.o").string();
  std::string headerPath = (tempDir / "unified_output.h").string();

  std::vector<std::string> args = {"-c",
                                   file1,
                                   file2,
                                   "-o",
                                   objPath,
                                   "--emit-header=" + headerPath,
                                   "--emit-all-functions",
                                   "-v"};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);
  EXPECT_TRUE(std::filesystem::exists(objPath));
  EXPECT_GT(std::filesystem::file_size(objPath), 0);
  EXPECT_TRUE(std::filesystem::exists(headerPath));

  std::string headerContent = readFileContent(headerPath);
  EXPECT_NE(headerContent.find("SensorDSP_process"), std::string::npos);
  EXPECT_NE(headerContent.find("Gain"), std::string::npos);
  EXPECT_NE(headerContent.find("Offset"), std::string::npos);

  std::filesystem::remove_all(tempDir);
}

TEST_F(StridecDriverTest, StandaloneFunctionLibraryWithFlag) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_standalone_fn_test";
  std::filesystem::create_directories(tempDir);

  std::string mathFile = STRIDELANG_TESTS_SOURCE_DIR "math_utils.stride";
  std::string objPath = (tempDir / "math_lib.o").string();
  std::string headerPath = (tempDir / "math_lib.h").string();

  std::vector<std::string> args = {"-c",
                                   mathFile,
                                   "-o",
                                   objPath,
                                   "--emit-header=" + headerPath,
                                   "--emit-all-functions",
                                   "-v"};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);
  EXPECT_TRUE(std::filesystem::exists(objPath));
  EXPECT_GT(std::filesystem::file_size(objPath), 0);
  EXPECT_TRUE(std::filesystem::exists(headerPath));

  std::string headerContent = readFileContent(headerPath);
  EXPECT_NE(headerContent.find("Gain"), std::string::npos);
  EXPECT_NE(headerContent.find("Offset"), std::string::npos);

  std::filesystem::remove_all(tempDir);
}

TEST_F(StridecDriverTest, DirectStaticArchiveOutput) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_direct_archive_test";
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  std::string archivePath = (tempDir / "libSensorDSP.a").string();

  std::vector<std::string> args = {"-c",
                                   inputFile,
                                   "-o",
                                   archivePath,
                                   "--target=thumbv6m-none-eabi",
                                   "-mcpu=cortex-m0plus",
                                   "-v"};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);
  EXPECT_TRUE(std::filesystem::exists(archivePath));
  EXPECT_GT(std::filesystem::file_size(archivePath), 0);

  // Validate standard Unix / GNU ar magic "!<arch>\n"
  EXPECT_TRUE(checkArMagic(archivePath));

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, ArduinoLibraryBundleDefaultArm) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_arduino_arm_test";
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  std::string libDir = (tempDir / "SensorDSP").string();

  std::vector<std::string> args = {"--emit-arduino-lib=" + libDir,
                                   "--arduino-name=SensorDSP", inputFile, "-v"};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);

  // 1. Verify library.properties
  std::string propsPath =
      (tempDir / "SensorDSP" / "library.properties").string();
  EXPECT_TRUE(std::filesystem::exists(propsPath));
  std::string propsContent = readFileContent(propsPath);
  EXPECT_NE(propsContent.find("name=SensorDSP"), std::string::npos);
  EXPECT_NE(propsContent.find("architectures=arm"), std::string::npos);
  EXPECT_NE(propsContent.find("precompiled=full"), std::string::npos);
  EXPECT_NE(propsContent.find("dot_a_linkage=true"), std::string::npos);
  EXPECT_NE(propsContent.find("ldflags=-lSensorDSP -lm"), std::string::npos);
  EXPECT_NE(propsContent.find("includes=SensorDSP.h"), std::string::npos);

  // 2. Verify C header & C++ compatibility stub
  std::string headerPath =
      (tempDir / "SensorDSP" / "src" / "SensorDSP.h").string();
  EXPECT_TRUE(std::filesystem::exists(headerPath));
  std::string headerContent = readFileContent(headerPath);
  EXPECT_NE(headerContent.find("SensorDSP_process"), std::string::npos);

  std::string stubPath =
      (tempDir / "SensorDSP" / "src" / "SensorDSP.cpp").string();
  EXPECT_TRUE(std::filesystem::exists(stubPath));
  std::string stubContent = readFileContent(stubPath);
  EXPECT_NE(stubContent.find("#include \"SensorDSP.h\""), std::string::npos);

  // 3. Verify Example Sketch
  std::string demoPath = (tempDir / "SensorDSP" / "examples" / "SensorDSPDemo" /
                          "SensorDSPDemo.ino")
                             .string();
  EXPECT_TRUE(std::filesystem::exists(demoPath));
  std::string demoContent = readFileContent(demoPath);
  EXPECT_NE(demoContent.find("#include <SensorDSP.h>"), std::string::npos);

  // 4. Verify all default ARM Cortex static archives
  std::vector<std::string> expectedMcus = {
      "cortex-m0plus", "cortex-m3", "cortex-m4", "cortex-m7", "cortex-m33"};
  for (const auto &mcu : expectedMcus) {
    std::filesystem::path archFile =
        tempDir / "SensorDSP" / "src" / mcu / "libSensorDSP.a";
    EXPECT_TRUE(std::filesystem::exists(archFile))
        << "Missing expected archive for MCU: " << mcu;
    EXPECT_GT(std::filesystem::file_size(archFile), 0);

    // Validate ar magic
    EXPECT_TRUE(checkArMagic(archFile.string()))
        << "Invalid ar magic for MCU: " << mcu;
  }

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, ArduinoLibraryBundleTargetedMcuAndCustomName) {
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path() / "stridec_arduino_mcu_test";
  std::error_code ec;
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  std::string libDir = (tempDir / "CustomFilter").string();

  std::vector<std::string> args = {
      "--emit-arduino-lib=" + libDir, "--arduino-name=CustomFilter",
      "--arduino-mcu=cortex-m4",      "--arduino-author=AudioLab",
      "--arduino-version=1.2.3",      inputFile};

  int result = strd::runStridec(args, out, err);
  EXPECT_EQ(result, 0);

  // 1. Verify library.properties
  std::string propsPath =
      (tempDir / "CustomFilter" / "library.properties").string();
  EXPECT_TRUE(std::filesystem::exists(propsPath));
  std::string propsContent = readFileContent(propsPath);
  EXPECT_NE(propsContent.find("name=CustomFilter"), std::string::npos);
  EXPECT_NE(propsContent.find("author=AudioLab"), std::string::npos);
  EXPECT_NE(propsContent.find("version=1.2.3"), std::string::npos);
  EXPECT_NE(propsContent.find("ldflags=-lCustomFilter -lm"), std::string::npos);

  // 2. Verify cortex-m4 archive exists
  std::filesystem::path m4Archive =
      tempDir / "CustomFilter" / "src" / "cortex-m4" / "libCustomFilter.a";
  EXPECT_TRUE(std::filesystem::exists(m4Archive));
  EXPECT_GT(std::filesystem::file_size(m4Archive), 0);

  // 3. Verify other MCUs were NOT generated
  std::filesystem::path m0Archive =
      tempDir / "CustomFilter" / "src" / "cortex-m0plus";
  EXPECT_FALSE(std::filesystem::exists(m0Archive));

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, DebugAndOptimizationFlags) {
  strd::StridecOptions opts;
  std::string errorMsg;

  // -g flag (full debug info)
  EXPECT_TRUE(strd::parseCommandLine({"-g", "-O0", "--build-type=debug"}, opts,
                                     errorMsg));
  EXPECT_TRUE(opts.debugInfo);
  EXPECT_EQ(opts.debugInfoLevel, "full");
  EXPECT_EQ(opts.optimizationLevel, 0);
  EXPECT_EQ(opts.buildType, "debug");

  // -gline-tables-only
  opts = strd::StridecOptions();
  EXPECT_TRUE(
      strd::parseCommandLine({"-gline-tables-only", "-O2"}, opts, errorMsg));
  EXPECT_TRUE(opts.debugInfo);
  EXPECT_EQ(opts.debugInfoLevel, "line-tables-only");
  EXPECT_EQ(opts.optimizationLevel, 2);

  // -g0 disables debug info
  opts = strd::StridecOptions();
  EXPECT_TRUE(strd::parseCommandLine({"-g0", "-O3"}, opts, errorMsg));
  EXPECT_FALSE(opts.debugInfo);
  EXPECT_EQ(opts.debugInfoLevel, "none");
  EXPECT_EQ(opts.optimizationLevel, 3);

  // Vectorization and loop unrolling flags
  opts = strd::StridecOptions();
  EXPECT_TRUE(strd::parseCommandLine({"-fvectorize", "-funroll-loops"}, opts,
                                     errorMsg));
  EXPECT_TRUE(opts.vectorize);
  EXPECT_FALSE(opts.noVectorize);
  EXPECT_TRUE(opts.unrollLoops);
  EXPECT_FALSE(opts.noUnrollLoops);

  opts = strd::StridecOptions();
  EXPECT_TRUE(strd::parseCommandLine({"-fno-vectorize", "-fno-unroll-loops"},
                                     opts, errorMsg));
  EXPECT_TRUE(opts.noVectorize);
  EXPECT_FALSE(opts.vectorize);
  EXPECT_TRUE(opts.noUnrollLoops);
  EXPECT_FALSE(opts.unrollLoops);
}

// Every example project in strideroot/examples builds into firmware in a
// temporary directory so the examples folder stays clean.
TEST_F(StridecDriverTest, ExamplesBuild) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  std::filesystem::path examplesDir =
      std::filesystem::path(strideRoot) / "examples";
  ASSERT_TRUE(std::filesystem::is_directory(examplesDir)) << examplesDir;

  const std::string avrGcc = strd::findAvrTool("avr-gcc", strideRoot);
  const std::string avrObjcopy = strd::findAvrTool("avr-objcopy", strideRoot);
  const bool hasAvr = !avrGcc.empty() && !avrObjcopy.empty();

  auto hasPicoSdk = [&]() -> bool {
    if (const char *env = std::getenv("PICO_SDK_PATH")) {
      if (*env && std::filesystem::exists(env)) {
        return true;
      }
    }
    const char *home = std::getenv("USERPROFILE");
    if (!home) {
      home = std::getenv("HOME");
    }
    if (home && std::filesystem::exists(std::filesystem::path(home) / ".pico-sdk" / "sdk")) {
      return true;
    }
    return false;
  }();

  std::vector<std::filesystem::path> projects;
  for (const auto &entry : std::filesystem::directory_iterator(examplesDir)) {
    if (!entry.is_directory()) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (name.empty() || name[0] == '.') {
      continue;
    }
    if (std::filesystem::exists(entry.path() / (name + ".stride"))) {
      projects.push_back(entry.path());
    } else {
      for (const auto &sub : std::filesystem::directory_iterator(entry.path())) {
        if (!sub.is_directory()) {
          continue;
        }
        const std::string subName = sub.path().filename().string();
        if (std::filesystem::exists(sub.path() / (subName + ".stride"))) {
          projects.push_back(sub.path());
        }
      }
    }
  }
  ASSERT_FALSE(projects.empty()) << examplesDir;

  int built = 0;
  std::error_code ec;
  for (const auto &projectDir : projects) {
    const std::string name = projectDir.filename().string();
    std::filesystem::path program = projectDir / (name + ".stride");
    EXPECT_TRUE(std::filesystem::exists(projectDir / "README.md"))
        << "example " << name << " has no README.md";

    auto build = [&](const std::filesystem::path &input,
                     const std::string &label,
                     const std::vector<std::string> &features,
                     const std::string &ext) {
      std::filesystem::path tempDir =
          std::filesystem::temp_directory_path(ec) / ("stride_example_" + label);
      std::filesystem::remove_all(tempDir, ec);
      std::filesystem::create_directories(tempDir, ec);
      std::ostringstream exampleOut;
      std::ostringstream exampleErr;
      strd::BoardBuildOptions bopts;
      bopts.inputFile = input.string();
      bopts.outputFile = (tempDir / (name + ext)).string();
      bopts.buildDir = (tempDir / "build").string();
      bopts.strideRoot = strideRoot;
      bopts.featureToggles = features;
      bopts.noPrompt = true;
      EXPECT_TRUE(strd::buildBoardFirmware(bopts, exampleOut, exampleErr))
          << label << ": " << exampleErr.str();
      EXPECT_TRUE(std::filesystem::exists(tempDir / (name + ext))) << label;
      std::filesystem::remove_all(tempDir, ec);
      ++built;
    };

    // A desktop program (use Desktop, no board): compiled to an object and
    // header, without writing (and downloading for) its CMake project
    auto buildDesktop = [&](const std::string &label,
                            const std::vector<std::string> &features) {
      std::filesystem::path tempDir =
          std::filesystem::temp_directory_path(ec) / ("stride_example_" + label);
      std::filesystem::remove_all(tempDir, ec);
      std::filesystem::create_directories(tempDir, ec);
      strd::BoardBuildOptions dopts;
      dopts.inputFile = program.string();
      dopts.outputFile = (tempDir / (name + ".o")).string();
      dopts.strideRoot = strideRoot;
      dopts.featureToggles = features;
      dopts.noProject = true;
      std::ostringstream desktopOut;
      std::ostringstream desktopErr;
      EXPECT_TRUE(strd::buildDesktopTarget(dopts, desktopOut, desktopErr))
          << label << ": " << desktopErr.str();
      EXPECT_TRUE(std::filesystem::exists(tempDir / (name + ".o"))) << label;
      std::filesystem::remove_all(tempDir, ec);
      ++built;
    };

    std::ifstream programIn(program);
    std::string source((std::istreambuf_iterator<char>(programIn)),
                       std::istreambuf_iterator<char>());
    programIn.close();

    // Builds the program with these feature toggles for the platform its
    // use line picks: AVR and Pico when their toolchains are installed, the
    // desktop when it names no board. Other platforms (STM32) are not built
    // here. Returns whether the program is an AVR one.
    auto buildFor = [&](const std::string &label,
                        const std::vector<std::string> &features) {
      strd::BoardBuildOptions inspectOpts;
      inspectOpts.inputFile = program.string();
      inspectOpts.strideRoot = strideRoot;
      inspectOpts.featureToggles = features;
      strd::BoardSpec spec;
      std::string specErr;
      if (!strd::inspectProgramBoard(inspectOpts, spec, specErr)) {
        buildDesktop(label, features); // no board, such as Desktop
        return false;
      }
      if (spec.platformName == "AVR") {
        if (hasAvr) {
          build(program, label, features, ".hex");
        }
        return true;
      }
      if (spec.platformName == "Pico" && hasPicoSdk) {
        build(program, label, features, ".uf2");
      }
      return false;
    };

    // A feature whose variants pick the use line (feature Board, feature
    // Setup): every variant is built.
    bool builtVariants = false;
    for (size_t featPos = source.find("feature ");
         featPos != std::string::npos;
         featPos = source.find("feature ", featPos + 8)) {
      if (featPos > 0 && source[featPos - 1] != '\n') {
        continue; // not at the start of a line
      }
      const auto nameEnd = source.find_first_of(" \t{\r\n", featPos + 8);
      const std::string feature = source.substr(featPos + 8, nameEnd - featPos - 8);
      bool picksUse = false;
      for (size_t at = source.find("@with(" + feature + "::");
           at != std::string::npos && !picksUse;
           at = source.find("@with(" + feature + "::", at + 1)) {
        const auto lineEnd = source.find_first_of("\r\n", at);
        picksUse = source.substr(at, lineEnd - at).find(") use ") != std::string::npos;
      }
      if (!picksUse) {
        continue;
      }
      const auto lb = source.find('[', featPos);
      const auto rb = source.find(']', lb);
      if (lb == std::string::npos || rb == std::string::npos) {
        ADD_FAILURE() << name << ": feature " << feature << " has no variants list";
        continue;
      }
      std::istringstream iss(source.substr(lb + 1, rb - lb - 1));
      std::string item;
      while (std::getline(iss, item, ',')) {
        const auto start = item.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) {
          continue;
        }
        const auto end = item.find_last_not_of(" \t\r\n");
        const std::string variant = item.substr(start, end - start + 1);
        buildFor(name + "_" + variant, {feature + "::" + variant});
      }
      builtVariants = true;
    }
    if (builtVariants) {
      continue;
    }

    if (!buildFor(name, {}) || !hasAvr) {
      continue;
    }

    // An AVR program with one use line: also built on each other rig in its
    // folder, imported in place of its own.
    auto usePos = source.find("\nuse ");
    if (usePos == std::string::npos) {
      ADD_FAILURE() << name << " has no use line";
      continue;
    }
    auto onPos = source.find(" on ", usePos);
    if (onPos == std::string::npos) {
      ADD_FAILURE() << name << " has no use ... on <Board>";
      continue;
    }
    auto lineEnd = source.find_first_of("\r\n", onPos);
    const std::string defaultRig = source.substr(onPos + 4, lineEnd - onPos - 4);
    for (const auto &file : std::filesystem::directory_iterator(projectDir)) {
      const std::string stem = file.path().stem().string();
      if (file.path().extension() != ".stride" || stem == name ||
          stem == defaultRig) {
        continue;
      }
      std::ifstream rigIn(file.path());
      std::string rigText((std::istreambuf_iterator<char>(rigIn)),
                          std::istreambuf_iterator<char>());
      if (rigText.find("hardwareBoard " + stem + " ") == std::string::npos) {
        continue;
      }
      std::string variant = source;
      variant.replace(onPos + 4, defaultRig.size(), stem);
      auto importPos = variant.find("import " + defaultRig + "\n");
      if (importPos == std::string::npos) {
        importPos = variant.find("import " + defaultRig + "\r");
      }
      if (importPos == std::string::npos) {
        ADD_FAILURE() << name << " does not import " << defaultRig;
        break;
      }
      variant.replace(importPos, 7 + defaultRig.size(),
                      "import " + stem + " as " + defaultRig);
      auto variantPath = projectDir / (".variant_" + stem + ".stride");
      {
        std::ofstream variantOut(variantPath);
        variantOut << variant;
      }
      build(variantPath, name + "_" + stem, {}, ".hex");
      std::filesystem::remove(variantPath, ec);
    }
  }
  if (built == 0) {
    GTEST_SKIP() << "no board toolchains installed";
  }
}

// The Mega's ports H to L are above the 8-bit data space: the header says
// so, and its 70 pins number D0-D53 then A0-A15.
TEST_F(StridecDriverTest, ArduinoMegaBoardHeader) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  strd::HardwareResolver resolver(strideRoot);
  std::string errMsg;
  auto mega = resolver.resolve("AVR", "ArduinoMega2560", &errMsg);
  ASSERT_TRUE(mega.has_value()) << errMsg;
  std::string header = strd::generateBoardHeader(*mega, errMsg);
  ASSERT_FALSE(header.empty()) << errMsg;
  EXPECT_NE(header.find("#define STRIDE_PIN_COUNT 70"), std::string::npos)
      << header;
  EXPECT_NE(header.find("#define STRIDE_PIN_REG_WIDE 1"), std::string::npos)
      << header;

  auto uno = resolver.resolve("AVR", "ArduinoUno", &errMsg);
  ASSERT_TRUE(uno.has_value()) << errMsg;
  EXPECT_EQ(strd::generateBoardHeader(*uno, errMsg).find("STRIDE_PIN_REG_WIDE"),
            std::string::npos);
}

TEST_F(StridecDriverTest, ArduinoUnoBoardHeaderAndFirmwareBuild) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  strd::HardwareResolver resolver(strideRoot);
  std::string errMsg;
  auto uno = resolver.resolve("AVR", "ArduinoUno", &errMsg);
  ASSERT_TRUE(uno.has_value()) << errMsg;

  std::string header = strd::generateBoardHeader(*uno, errMsg);
  ASSERT_FALSE(header.empty()) << errMsg;
  EXPECT_NE(header.find("#define STRIDE_PIN_COUNT 20"), std::string::npos);
  EXPECT_NE(header.find("#define STRIDE_SERIAL_BAUD 115200UL"), std::string::npos);
  EXPECT_NE(header.find("STRIDE_PIN_OUTPUT_REGS"), std::string::npos);

  const std::string avrGcc = strd::findAvrTool("avr-gcc", strideRoot);
  const std::string avrObjcopy = strd::findAvrTool("avr-objcopy", strideRoot);
  if (avrGcc.empty() || avrObjcopy.empty()) {
    GTEST_SKIP() << "avr-gcc / avr-objcopy not installed";
  }

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_uno_blinky_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::filesystem::path blinkStride = tempDir / "blinky.stride";
  {
    std::ofstream f(blinkStride);
    f << "use AVR version 1.0 on ArduinoUno\n\n"
      << "signal Millis { type: UInt32 domain: AvrTickDomain }\n"
      << "signal Wave { type: Real domain: AvrTickDomain }\n"
      << "switch LedOn { domain: AvrTickDomain }\n\n"
      << "[13, 1] >> __AvrPinMode();\n"
      << "__AvrMillis() >> Millis;\n"
      << "Millis * 0.0062832 >> __Sin() >> Wave;\n"
      << "[Wave, 0.0] >> Greater() >> LedOn;\n"
      << "[13, LedOn] >> __AvrPinWrite();\n";
  }

  std::filesystem::path hexOut = tempDir / "blinky.hex";
  strd::BoardBuildOptions bopts;
  bopts.inputFile = blinkStride.string();
  bopts.outputFile = hexOut.string();
  bopts.buildDir = (tempDir / "build").string();
  bopts.strideRoot = strideRoot;
  EXPECT_TRUE(strd::buildBoardFirmware(bopts, out, err)) << err.str();
  EXPECT_TRUE(std::filesystem::exists(hexOut));
  EXPECT_GT(std::filesystem::file_size(hexOut), 0u);
  EXPECT_TRUE(std::filesystem::exists(tempDir / "blinky.elf"));

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, ArduinoUnoIsrBoardHeaderAndFirmwareBuild) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  strd::HardwareResolver resolver(strideRoot);
  std::string errMsg;
  auto uno = resolver.resolve("AVR", "ArduinoUno", &errMsg);
  ASSERT_TRUE(uno.has_value()) << errMsg;

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_uno_isr_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::filesystem::path rigFile = tempDir / "IsrRig.stride";
  {
    std::ofstream f(rigFile);
    f << "package IsrRig\n"
      << "import Gpio\n"
      << "import ArduinoUno\n"
      << "hardwareBoard IsrRig { overlays: ArduinoUno }\n"
      << "gpioPin Button { pin: ArduinoUno::D2 mode: Gpio::PinInput pull: Gpio::PullUp interrupt: Gpio::InterruptFalling }\n"
      << "gpioPin FastOutPin { pin: ArduinoUno::D8 mode: Gpio::PinOutput initial: off }\n";
  }

  std::filesystem::path progFile = tempDir / "isr_prog.stride";
  {
    std::ofstream f(progFile);
    f << "use AVR version 1.0 on IsrRig\n"
      << "import DigitalIO\n"
      << "import IsrRig\n"
      << "_domainDefinition PinEdgeIsrDomain {\n"
      << "    framework: _AvrFramework\n"
      << "    parentDomain: RootDomain\n"
      << "    requiresResources: [_RootContext, _AvrProcessor, _AvrFlashMemory, _AvrSram, _AvrGpio]\n"
      << "    execution: ExecutionInterrupt\n"
      << "    trigger: IsrRig::Button\n"
      << "    rate: none\n"
      << "}\n"
      << "switch EdgeState { domain: PinEdgeIsrDomain default: off }\n"
      << "EdgeState >> Not() >> EdgeState;\n"
      << "EdgeState >> DigitalIO::DigitalOut(pin: IsrRig::FastOutPin);\n"
      << "signal TimerTicks { type: Int16 domain: AvrTimer1IsrDomain default: 0 }\n"
      << "TimerTicks + 1 >> TimerTicks;\n";
  }

  strd::StrideEnvironment env(strideRoot);
  env.setTarget("avr", "atmega328p", "");
  ASSERT_TRUE(env.generateIr(progFile.string(), false));

  std::string header =
      strd::generateBoardHeader(*uno, errMsg, env.mStrideEnv.m_tree);
  ASSERT_FALSE(header.empty()) << errMsg;
  EXPECT_NE(header.find("#define STRIDE_ISR_TIMER1_COMPA_VECT AvrTimer1IsrDomain"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("#define STRIDE_ISR_INT0_VECT PinEdgeIsrDomain"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("ISR(TIMER1_COMPA_vect)"), std::string::npos) << header;
  EXPECT_NE(header.find("ISR(INT0_vect)"), std::string::npos) << header;

  const std::string avrGcc = strd::findAvrTool("avr-gcc", strideRoot);
  const std::string avrObjcopy = strd::findAvrTool("avr-objcopy", strideRoot);
  if (!avrGcc.empty() && !avrObjcopy.empty()) {
    std::filesystem::path hexOut = tempDir / "isr_prog.hex";
    strd::BoardBuildOptions bopts;
    bopts.inputFile = progFile.string();
    bopts.outputFile = hexOut.string();
    bopts.buildDir = (tempDir / "build").string();
    bopts.strideRoot = strideRoot;
    EXPECT_TRUE(strd::buildBoardFirmware(bopts, out, err)) << err.str();
    EXPECT_TRUE(std::filesystem::exists(hexOut));
  }

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, ArduinoUnoEventDomainBoardHeaderAndFirmwareBuild) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  strd::HardwareResolver resolver(strideRoot);
  std::string errMsg;
  auto uno = resolver.resolve("AVR", "ArduinoUno", &errMsg);
  ASSERT_TRUE(uno.has_value()) << errMsg;

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_uno_event_domain_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::filesystem::path rigFile = tempDir / "EventRig.stride";
  {
    std::ofstream f(rigFile);
    f << "package EventRig\n"
      << "import Gpio\n"
      << "import ArduinoUno\n"
      << "hardwareBoard EventRig { overlays: ArduinoUno }\n"
      << "gpioPin Button0 { pin: ArduinoUno::D2 mode: Gpio::PinInput pull: Gpio::PullUp interrupt: Gpio::InterruptFalling }\n"
      << "gpioPin ButtonA { pin: ArduinoUno::D8 mode: Gpio::PinInput pull: Gpio::PullUp interrupt: Gpio::InterruptBothEdges }\n"
      << "gpioPin ButtonB { pin: ArduinoUno::D9 mode: Gpio::PinInput pull: Gpio::PullUp interrupt: Gpio::InterruptBothEdges }\n"
      << "gpioPin OutPin  { pin: ArduinoUno::D7 mode: Gpio::PinOutput initial: off }\n";
  }

  std::filesystem::path progFile = tempDir / "event_prog.stride";
  {
    std::ofstream f(progFile);
    f << "use AVR version 1.0 on EventRig\n"
      << "import DigitalIO\n"
      << "import EventRig\n"
      << "eventDomain Int0Event { trigger: EventRig::Button0 }\n"
      << "eventDomain PcintEventA { trigger: EventRig::ButtonA }\n"
      << "eventDomain PcintEventB { trigger: EventRig::ButtonB }\n"
      << "switch EdgeState { domain: Int0Event default: off }\n"
      << "EdgeState >> Not() >> EdgeState;\n"
      << "EdgeState >> DigitalIO::DigitalOut(pin: EventRig::OutPin);\n"
      << "signal CountA { type: Int16 domain: PcintEventA default: 0 }\n"
      << "CountA + 1 >> CountA;\n"
      << "signal CountB { type: Int16 domain: PcintEventB default: 0 }\n"
      << "CountB + 1 >> CountB;\n";
  }

  strd::StrideEnvironment env(strideRoot);
  env.setTarget("avr", "atmega328p", "");
  ASSERT_TRUE(env.generateIr(progFile.string(), false));

  std::string header =
      strd::generateBoardHeader(*uno, errMsg, env.mStrideEnv.m_tree);
  ASSERT_FALSE(header.empty()) << errMsg;
  EXPECT_NE(header.find("ISR(INT0_vect)"), std::string::npos) << header;
  EXPECT_NE(header.find("Int0Event_process(__stride_Int0Event_state)"),
            std::string::npos)
      << header;
  auto firstPcint = header.find("ISR(PCINT0_vect)");
  ASSERT_NE(firstPcint, std::string::npos) << header;
  EXPECT_EQ(header.find("ISR(PCINT0_vect)", firstPcint + 1), std::string::npos)
      << header;
  EXPECT_NE(header.find("PcintEventA_process(__stride_PcintEventA_state)"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("PcintEventB_process(__stride_PcintEventB_state)"),
            std::string::npos)
      << header;

  const std::string avrGcc = strd::findAvrTool("avr-gcc", strideRoot);
  const std::string avrObjcopy = strd::findAvrTool("avr-objcopy", strideRoot);
  if (!avrGcc.empty() && !avrObjcopy.empty()) {
    std::filesystem::path hexOut = tempDir / "event_prog.hex";
    strd::BoardBuildOptions bopts;
    bopts.inputFile = progFile.string();
    bopts.outputFile = hexOut.string();
    bopts.buildDir = (tempDir / "build").string();
    bopts.strideRoot = strideRoot;
    EXPECT_TRUE(strd::buildBoardFirmware(bopts, out, err)) << err.str();
    EXPECT_TRUE(std::filesystem::exists(hexOut));
  }

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, RaspberryPiPicoEventDomainBoardHeaderAndFirmwareBuild) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  strd::HardwareResolver resolver(strideRoot);
  std::string errMsg;
  auto pico = resolver.resolve("Pico", "RaspberryPiPico", &errMsg);
  ASSERT_TRUE(pico.has_value()) << errMsg;

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_pico_event_domain_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::filesystem::path rigFile = tempDir / "PicoEventRig.stride";
  {
    std::ofstream f(rigFile);
    f << "package PicoEventRig\n"
      << "import Gpio\n"
      << "import RaspberryPiPico\n"
      << "hardwareBoard PicoEventRig { overlays: RaspberryPiPico }\n"
      << "gpioPin Button { pin: RaspberryPiPico::GP14 mode: Gpio::PinInput pull: Gpio::PullUp interrupt: Gpio::InterruptFalling }\n"
      << "gpioPin LedOut { pin: RaspberryPiPico::LED mode: Gpio::PinOutput initial: off }\n";
  }

  std::filesystem::path progFile = tempDir / "pico_event_prog.stride";
  {
    std::ofstream f(progFile);
    f << "use Pico version 1.0 on PicoEventRig\n"
      << "import DigitalIO\n"
      << "import PicoEventRig\n"
      << "eventDomain ButtonIsr {\n"
      << "    trigger: PicoEventRig::Button\n"
      << "    priority: 1\n"
      << "}\n"
      << "switch EdgeState { domain: ButtonIsr default: off }\n"
      << "EdgeState >> Not() >> EdgeState;\n"
      << "EdgeState >> DigitalIO::DigitalOut(pin: PicoEventRig::LedOut);\n";
  }

  strd::StrideEnvironment env(strideRoot);
  env.setTarget("thumbv6m-none-eabi", "cortex-m0plus", "");
  ASSERT_TRUE(env.generateIr(progFile.string(), false));

  std::string header =
      strd::generatePicoBoardHeader(*pico, errMsg, env.mStrideEnv.m_tree);
  ASSERT_FALSE(header.empty()) << errMsg;
  EXPECT_NE(header.find("#define STRIDE_PICO_ISR_PIN_14 ButtonIsr"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("ButtonIsr_process(__stride_ButtonIsr_state)"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("gpio_set_irq_enabled_with_callback(14u, GPIO_IRQ_EDGE_FALL, true, &stride_pico_gpio_irq_callback)"),
            std::string::npos)
      << header;
  EXPECT_NE(header.find("irq_set_priority(IO_IRQ_BANK0, (uint8_t)1)"),
            std::string::npos)
      << header;

  auto hasPicoSdk = [&]() -> bool {
    if (const char *env = std::getenv("PICO_SDK_PATH")) {
      if (*env && std::filesystem::exists(env)) {
        return true;
      }
    }
    const char *home = std::getenv("USERPROFILE");
    if (!home) {
      home = std::getenv("HOME");
    }
    if (home && std::filesystem::exists(std::filesystem::path(home) / ".pico-sdk" / "sdk")) {
      return true;
    }
    return false;
  }();

  if (hasPicoSdk) {
    std::filesystem::path uf2Out = tempDir / "pico_event_prog.uf2";
    strd::BoardBuildOptions bopts;
    bopts.inputFile = progFile.string();
    bopts.outputFile = uf2Out.string();
    bopts.buildDir = (tempDir / "build").string();
    bopts.strideRoot = strideRoot;
    bopts.noPrompt = true;
    EXPECT_TRUE(strd::buildBoardFirmware(bopts, out, err)) << err.str();
    EXPECT_TRUE(std::filesystem::exists(uf2Out));
  }

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, DevicesCommandJsonListsHostDesktop) {
  EXPECT_EQ(strd::runDevicesCommand({"--json"}, out, err), 0) << err.str();
  EXPECT_NE(out.str().find("\"kind\": \"desktop\""), std::string::npos);
  EXPECT_NE(out.str().find("\"id\": \"localhost\""), std::string::npos);
}

TEST_F(StridecDriverTest, DebugConfigCommandDesktopAndEmbeddedJson) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  std::string desktopFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";
  EXPECT_EQ(strd::runDebugConfigCommand({"--json", desktopFile}, strideRoot, out, err), 0)
      << err.str();
  EXPECT_NE(out.str().find("\"kind\": \"desktop\""), std::string::npos);
  EXPECT_NE(out.str().find("\"type\": \"stdio\""), std::string::npos);

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_dbg_cfg_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);
  std::filesystem::path unoFile = tempDir / "uno_prog.stride";
  {
    std::ofstream f(unoFile);
    f << "use AVR version 1.0 on ArduinoUno\n"
      << "signal X { type: Real domain: AvrTickDomain }\n";
  }
  out.str("");
  err.str("");
  EXPECT_EQ(strd::runDebugConfigCommand({"--json", unoFile.string()}, strideRoot, out, err), 0)
      << err.str();
  EXPECT_NE(out.str().find("\"kind\": \"embedded\""), std::string::npos);
  EXPECT_NE(out.str().find("\"board\": \"ArduinoUno\""), std::string::npos);
  EXPECT_NE(out.str().find("\"runner\": \"avrdude\""), std::string::npos);
  EXPECT_NE(out.str().find("\"type\": \"serial\""), std::string::npos);
  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, UnifiedBuildAndRunDesktopTarget) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  std::string inputFile = STRIDELANG_TESTS_SOURCE_DIR "sensor_dsp.stride";

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_unified_desktop_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::filesystem::path objOut = tempDir / "sensor_dsp.o";
  EXPECT_EQ(strd::runUnifiedCommand({inputFile, "-o", objOut.string()}, strideRoot, "build", out, err), 0)
      << err.str();
  EXPECT_TRUE(std::filesystem::exists(objOut));
  EXPECT_TRUE(std::filesystem::exists(tempDir / "sensor_dsp.h"));
  EXPECT_TRUE(std::filesystem::exists(tempDir / "sensor_dsp.target.json"));
  // The CMake project goes beside the output, not the source
  EXPECT_TRUE(std::filesystem::exists(tempDir / "sensor_dsp_desktop" /
                                      "CMakeLists.txt"));
  EXPECT_TRUE(std::filesystem::exists(tempDir / "sensor_dsp_desktop" /
                                      "generated" / "manifest.json"));

  // Without the project, stride run runs the program in the JIT
  out.str("");
  err.str("");
  EXPECT_EQ(strd::runUnifiedCommand({inputFile, "-o", objOut.string(),
                                     "--no-project"},
                                    strideRoot, "run", out, err),
            0)
      << err.str();
  EXPECT_NE(out.str().find("Running desktop JIT target"), std::string::npos);

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, ProbeAndUploadMethodCliOptions) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  EXPECT_EQ(strd::runUnifiedCommand({"--help"}, strideRoot, "flash", out, err), 0);
  EXPECT_NE(out.str().find("--probe"), std::string::npos);
  EXPECT_NE(out.str().find("--upload-method"), std::string::npos);
  EXPECT_NE(out.str().find("--probe-interface"), std::string::npos);
  EXPECT_NE(out.str().find("--no-board-check"), std::string::npos);

  out.str("");
  err.str("");
  EXPECT_EQ(strd::runUnifiedCommand({"x.stride", "--probe"}, strideRoot, "build", out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);

  out.str("");
  err.str("");
  EXPECT_EQ(strd::runUnifiedCommand({"x.stride", "--upload-method=openocd"}, strideRoot, "build", out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);

  out.str("");
  err.str("");
  EXPECT_EQ(strd::runUnifiedCommand({"x.stride", "--probe-interface=interface/jlink.cfg"}, strideRoot, "build", out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);

  out.str("");
  err.str("");
  EXPECT_EQ(strd::runUnifiedCommand({"x.stride", "--no-board-check"}, strideRoot, "build", out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);

  out.str("");
  err.str("");
  EXPECT_EQ(strd::runBoardBuild({"x.stride", "--no-board-check"}, strideRoot, false, out, err), 1);
  EXPECT_NE(err.str().find("use 'stride flash'"), std::string::npos);
}

TEST_F(StridecDriverTest, PicoUploadMethodResolution) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_pico_upload_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);
  std::filesystem::path picoFile = tempDir / "pico_prog.stride";
  {
    std::ofstream f(picoFile);
    f << "use Pico version 1.0 on RaspberryPiPico\n"
      << "signal X { type: Real domain: PicoTickDomain }\n";
  }

  strd::BoardBuildOptions opts;
  opts.inputFile = picoFile.string();
  opts.strideRoot = strideRoot;

  strd::TargetDescriptor desc;
  std::string errMsg;
  ASSERT_TRUE(strd::inspectTargetDescriptor(opts, desc, errMsg)) << errMsg;
  EXPECT_EQ(desc.board, "RaspberryPiPico");
  EXPECT_EQ(desc.flashRunner, "picotool");
  EXPECT_EQ(desc.chip, "RP2040");

  opts.useProbe = true;
  desc = {};
  ASSERT_TRUE(strd::inspectTargetDescriptor(opts, desc, errMsg)) << errMsg;
  EXPECT_EQ(desc.flashRunner, "openocd");
  EXPECT_EQ(desc.debugAdapter, "cortex-debug");

  opts.useProbe = false;
  opts.uploadMethod = "probe-rs";
  desc = {};
  ASSERT_TRUE(strd::inspectTargetDescriptor(opts, desc, errMsg)) << errMsg;
  EXPECT_EQ(desc.flashRunner, "probe-rs");
  EXPECT_EQ(desc.monitorType, "rtt");
  EXPECT_EQ(desc.debugAdapter, "probe-rs");
  EXPECT_EQ(desc.chip, "RP2040");

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, STM32F4DiscoveryTargetAndCompile) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  strd::HardwareResolver resolver(strideRoot);
  std::string errMsg;
  auto f4 = resolver.resolve("STM32F4", "STM32F4Discovery", &errMsg);
  ASSERT_TRUE(f4.has_value()) << errMsg;
  EXPECT_EQ(f4->stringProperty("triple"), "thumbv7em-none-eabihf");
  EXPECT_EQ(f4->stringProperty("cpu"), "cortex-m4");
  EXPECT_EQ(strd::coreClock(*f4).hz.value_or(0), 168000000);
  EXPECT_EQ(f4->recordInt("memory", "flash").value_or(0), 1048576);
  EXPECT_EQ(f4->recordInt("memory", "ram").value_or(0), 131072);
  ASSERT_TRUE(f4->boardPin("LED").has_value());
  EXPECT_EQ(f4->boardPin("LED")->port, "GPIOD");
  EXPECT_EQ(f4->boardPin("LED")->bit, 12);
  ASSERT_TRUE(f4->boardPin("LED_ORANGE").has_value());
  EXPECT_EQ(f4->boardPin("LED_ORANGE")->bit, 13);
  ASSERT_TRUE(f4->boardPin("LED_RED").has_value());
  EXPECT_EQ(f4->boardPin("LED_RED")->bit, 14);
  ASSERT_TRUE(f4->boardPin("LED_BLUE").has_value());
  EXPECT_EQ(f4->boardPin("LED_BLUE")->bit, 15);
  ASSERT_TRUE(f4->boardPin("BUTTON").has_value());
  EXPECT_EQ(f4->boardPin("BUTTON")->port, "GPIOA");
  EXPECT_EQ(f4->boardPin("BUTTON")->bit, 0);

  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_stm32f4_disco_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);

  std::filesystem::path rigFile = tempDir / "F4Rig.stride";
  {
    std::ofstream f(rigFile);
    f << "package F4Rig\n"
      << "import Gpio\n"
      << "import STM32F4Discovery\n"
      << "hardwareBoard F4Rig { overlays: STM32F4Discovery }\n"
      << "gpioPin Button { pin: STM32F4Discovery::BUTTON mode: Gpio::PinInput pull: Gpio::PullNone activeLow: off }\n"
      << "gpioPin Status { pin: STM32F4Discovery::LED mode: Gpio::PinOutput initial: off }\n"
      << "gpioPin Relay  { pin: STM32F4Discovery::PD7 mode: Gpio::PinOutput outputType: Gpio::OutputOpenDrain activeLow: on initial: off }\n";
  }

  std::filesystem::path progFile = tempDir / "f4_blink.stride";
  {
    std::ofstream f(progFile);
    f << "use STM32F4 version 1.0 on F4Rig\n"
      << "import DigitalIO\n"
      << "import Strings\n"
      << "import F4Rig\n"
      << "switch Blink { default: off domain: PlatformLoopDomain }\n"
      << "signal Count { type: Int default: 0 domain: PlatformLoopDomain }\n"
      << "string Line { maxSize: 24 domain: PlatformLoopDomain }\n"
      << "Blink >> Not() >> Blink;\n"
      << "Blink >> DigitalIO::Led(pin: F4Rig::Status);\n"
      << "(Count + 1) >> Count;\n"
      << "[ \"tick: {}\", Count ] >> Format() >> Line;\n"
      << "Line >> PrintLn();\n"
      << "0.5 >> Sleep(domain: PlatformLoopDomain);\n"
      << "switch Pressed { default: off domain: PlatformTimerDomain }\n"
      << "F4Rig::Button >> DigitalIO::DigitalIn() >> Pressed;\n"
      << "Pressed >> DigitalIO::DigitalOut(pin: F4Rig::Relay);\n";
  }

  strd::BoardBuildOptions opts;
  opts.inputFile = progFile.string();
  opts.strideRoot = strideRoot;

  strd::TargetDescriptor desc;
  ASSERT_TRUE(strd::inspectTargetDescriptor(opts, desc, errMsg)) << errMsg;
  EXPECT_EQ(desc.system, "STM32F4");
  EXPECT_EQ(desc.board, "F4Rig");
  EXPECT_EQ(desc.framework, "STM32");
  EXPECT_EQ(desc.triple, "thumbv7em-none-eabihf");
  EXPECT_EQ(desc.cpu, "cortex-m4");
  EXPECT_EQ(desc.flashRunner, "openocd");
  EXPECT_EQ(desc.debugAdapter, "cortex-debug");
  EXPECT_EQ(desc.chip, "STM32F407VGTx");

  opts.uploadMethod = "probe-rs";
  desc = {};
  ASSERT_TRUE(strd::inspectTargetDescriptor(opts, desc, errMsg)) << errMsg;
  EXPECT_EQ(desc.flashRunner, "probe-rs");
  EXPECT_EQ(desc.monitorType, "rtt");
  EXPECT_EQ(desc.debugAdapter, "probe-rs");
  EXPECT_EQ(desc.chip, "STM32F407VGTx");

  std::filesystem::path objFile = tempDir / "f4_blink.o";
  out.str("");
  err.str("");
  EXPECT_EQ(strd::runStridec({"-c", progFile.string(), "-o", objFile.string(),
                              "--strideroot=" + strideRoot},
                             out, err),
            0)
      << err.str();
  EXPECT_TRUE(std::filesystem::exists(objFile));
  EXPECT_GT(std::filesystem::file_size(objFile), 0u);

  std::filesystem::remove_all(tempDir, ec);
}

// A board names no platform. Its platform is the one whose supportedDevices
// lists its device: --boardOverride without `use` finds it, and `use` of a
// platform that can't run the chip is an error.
TEST_F(StridecDriverTest, BoardPlatformComesFromSupportedDevices) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  std::error_code ec;
  std::filesystem::path tempDir =
      std::filesystem::temp_directory_path(ec) / "stride_board_platform_test";
  std::filesystem::remove_all(tempDir, ec);
  std::filesystem::create_directories(tempDir, ec);
  {
    std::ofstream f(tempDir / "F4Rig.stride");
    f << "package F4Rig\n"
      << "import Gpio\n"
      << "import STM32F4Discovery\n"
      << "hardwareBoard F4Rig { overlays: STM32F4Discovery }\n"
      << "gpioPin Status { pin: STM32F4Discovery::LED mode: Gpio::PinOutput initial: off }\n";
  }
  auto writeProgram = [&](const std::string &name, const std::string &use) {
    std::ofstream f(tempDir / name);
    f << use << "import DigitalIO\n"
      << "import F4Rig\n"
      << "switch Blink { default: off domain: PlatformLoopDomain }\n"
      << "Blink >> Not() >> Blink;\n"
      << "Blink >> DigitalIO::Led(pin: F4Rig::Status);\n"
      << "0.5 >> Sleep(domain: PlatformLoopDomain);\n";
    return (tempDir / name).string();
  };

  std::string errMsg;
  strd::BoardSpec spec;
  ASSERT_TRUE(strd::inspectProgramBoard(writeProgram("no_use.stride", ""),
                                        strideRoot, "F4Rig", spec, errMsg))
      << errMsg;
  EXPECT_EQ(spec.platformName, "STM32F4");
  EXPECT_EQ(spec.boardName, "F4Rig");

  const std::string wrong =
      writeProgram("wrong_use.stride", "use AVR version 1.0 on F4Rig\n");
  out.str("");
  err.str("");
  EXPECT_NE(strd::runStridec({"-c", wrong, "-o", (tempDir / "w.o").string(),
                              "--strideroot=" + strideRoot},
                             out, err),
            0);
  // stridec prints resolver errors through the logger, so read them from the
  // resolver.
  auto tree = strd::AST::parseFile(wrong.c_str(), nullptr);
  ASSERT_NE(tree, nullptr);
  strd::CodeResolver resolver(tree, strideRoot);
  resolver.process();
  std::string mismatch;
  for (const auto &error : resolver.getErrors()) {
    if (error.type == strd::LangError::InvalidHardware) {
      mismatch += error.getErrorText() + "\n";
    }
  }
  EXPECT_NE(mismatch.find("platform 'AVR' does not support 'F4Rig' "
                          "(device 'STM32F407VG'); platforms that do: STM32F4"),
            std::string::npos)
      << mismatch;

  std::filesystem::remove_all(tempDir, ec);
}

TEST_F(StridecDriverTest, Stm32BoardClocksAndConsoleFromData) {
  std::string strideRoot = strd::ASTFunctions::getDefaultStrideRoot();
  std::error_code ec;
  std::filesystem::path dir =
      std::filesystem::temp_directory_path(ec) / "stride_stm32_board_test";
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  auto board = [&](const std::string &name, const std::string &body) {
    std::ofstream(dir / (name + ".stride"))
        << "import STM32F4Discovery\nhardwareBoard " << name
        << " { overlays: STM32F4Discovery " << body << " }\n";
  };
  board("FastF4", "clockSettings: [clockSetting MainPll { multiplier: 400 }]");
  board("SlowApb", "clockSettings: [clockSetting Pclk1 { divide: 2 }]");
  board("HalfAhb", "clockSettings: [clockSetting Hclk { divide: 2 }] "
                   "clock: 168000000");
  board("HalfAhbNoClock", "clockSettings: [clockSetting Hclk { divide: 2 }]");
  board("HalfAhbClock",
        "clockSettings: [clockSetting Hclk { divide: 2 }] clock: 84000000");
  board("CrystalF4", "clockSettings: [clockSetting PllSource { select: Hse }, "
                     "clockSetting MainPll { refDivider: 8 }]");
  board("NoSuchUart", "console: { peripheral: USART9 }");
  board("SlowConsole", "clockSettings: [clockSetting Pclk1 { divide: 16 }]");
  std::ofstream(dir / "FastG0.stride")
      << "import NucleoG0B1RE\nhardwareBoard FastG0 { overlays: NucleoG0B1RE "
         "clockSettings: [clockSetting MainPll { multiplier: 10 }] }\n";

  strd::HardwareResolver resolver(strideRoot);
  resolver.addSearchDirectory(dir.generic_string());
  auto resolve = [&](const std::string &name, strd::Stm32Board &out,
                     std::string &error) {
    auto hw = resolver.resolve("STM32F4", name, &error);
    EXPECT_TRUE(hw.has_value()) << error;
    return hw && strd::resolveStm32Board(*hw, out, error);
  };

  // The family's default: 168 MHz from the 16 MHz HSI.
  strd::Stm32Board f4;
  std::string error;
  ASSERT_TRUE(resolve("STM32F4Discovery", f4, error)) << error;
  EXPECT_EQ(f4.cpu, "cortex-m4");
  EXPECT_EQ(f4.fpu, "fpv4-sp-d16");
  EXPECT_EQ(f4.flashBytes, 1048576);
  EXPECT_EQ(f4.clock.coreHz, 168000000);
  EXPECT_EQ(f4.clock.tree.coreClock, "Hclk");
  EXPECT_EQ(f4.clock.tree.hz("Pclk1"), 42000000);
  EXPECT_EQ(f4.clock.tree.hz("Pclk2"), 84000000);
  EXPECT_EQ(f4.clock.tree.hz("PllQ"), 48000000);
  EXPECT_EQ(f4.clock.start.operations.size(), 13u);
  ASSERT_TRUE(f4.console.present);
  EXPECT_EQ(f4.console.base, 0x40004400);
  EXPECT_TRUE(f4.console.usartV1);
  EXPECT_EQ(f4.console.clock, "Pclk1");
  EXPECT_EQ(f4.console.clockHz, 42000000);
  EXPECT_EQ(f4.console.alternateFunction, 7);
  EXPECT_EQ(f4.console.tx.portBase, 0x40020000);
  EXPECT_EQ(f4.console.tx.bit, 2);
  EXPECT_EQ(f4.console.rx.bit, 3);
  auto f4hw = resolver.resolve("STM32F4", "STM32F4Discovery", &error);
  ASSERT_TRUE(f4hw.has_value());
  const std::string header = strd::stm32BoardHeader(*f4hw, f4);
  EXPECT_NE(header.find("#define STRIDE_CORE_CLOCK_HZ 168000000UL"),
            std::string::npos);
  EXPECT_NE(header.find(" *   Pclk1 42 MHz\n"), std::string::npos);
  // The program starts the clocks itself (__stride_clocks_start), so the
  // header has no steps for the runtime.
  EXPECT_EQ(header.find("STRIDE_CLOCK"), std::string::npos) << header;
  EXPECT_EQ(header.find("STRIDE_RCC"), std::string::npos);
  EXPECT_NE(header.find("#define STRIDE_CONSOLE_BASE 0x40004400UL"),
            std::string::npos);
  EXPECT_NE(header.find("#define STRIDE_CONSOLE_USART_V1 1"), std::string::npos);

  // The F7 family needs over-drive at 216 MHz; the F746G-DISCO console is
  // USART1 on APB2.
  auto f7hw = resolver.resolve("STM32F7", "STM32F746GDiscovery", &error);
  ASSERT_TRUE(f7hw.has_value()) << error;
  strd::Stm32Board f7;
  ASSERT_TRUE(strd::resolveStm32Board(*f7hw, f7, error)) << error;
  EXPECT_EQ(f7.clock.coreHz, 216000000);
  EXPECT_EQ(f7.fpu, "fpv5-sp-d16");
  EXPECT_FALSE(f7.console.usartV1);
  EXPECT_EQ(f7.console.clock, "Pclk2");
  EXPECT_EQ(f7.console.clockHz, 108000000);
  EXPECT_TRUE(std::any_of(f7.clock.start.operations.begin(),
                          f7.clock.start.operations.end(), [](const auto &op) {
                            return op.reason == "PWR: over-drive on (ODEN)";
                          }));
  auto nucleo = resolver.resolve("STM32F7", "NucleoF767ZI", &error);
  ASSERT_TRUE(nucleo.has_value()) << error;
  strd::Stm32Board n;
  ASSERT_TRUE(strd::resolveStm32Board(*nucleo, n, error)) << error;
  EXPECT_EQ(n.fpu, "fpv5-d16");
  EXPECT_EQ(n.console.base, 0x40004800);
  EXPECT_EQ(n.console.tx.portBase, 0x40020C00);
  auto saturn = resolver.resolve("STM32F7", "SaturnM7", &error);
  ASSERT_TRUE(saturn.has_value()) << error;
  strd::Stm32Board s;
  ASSERT_TRUE(strd::resolveStm32Board(*saturn, s, error)) << error;
  ASSERT_TRUE(s.console.present);
  EXPECT_EQ(s.console.base, 0x40005000);
  EXPECT_EQ(s.console.alternateFunction, 8);
  EXPECT_EQ(s.console.tx.portBase, 0x40020800);
  EXPECT_EQ(s.console.tx.bit, 12);
  EXPECT_EQ(s.console.rx.portBase, 0x40020C00);
  EXPECT_EQ(s.console.rx.bit, 2);

  // The G0: 64 MHz from HSI16 through the PLL's R output, one APB bus, the
  // console USART2 (stm32.usart.v3) on it.
  auto g0hw = resolver.resolve("STM32G0", "NucleoG0B1RE", &error);
  ASSERT_TRUE(g0hw.has_value()) << error;
  strd::Stm32Board g0;
  ASSERT_TRUE(strd::resolveStm32Board(*g0hw, g0, error)) << error;
  EXPECT_EQ(g0.cpu, "cortex-m0plus");
  EXPECT_EQ(g0.fpu, "");
  EXPECT_EQ(g0.flashBytes, 524288);
  EXPECT_EQ(g0.ramBytes, 147456);
  EXPECT_EQ(g0.clock.coreHz, 64000000);
  EXPECT_EQ(g0.clock.tree.hz("MainPll"), 128000000);
  ASSERT_TRUE(g0.console.present);
  EXPECT_EQ(g0.console.base, 0x40004400);
  EXPECT_FALSE(g0.console.usartV1);
  // USART2 counts its RCC_CCIPR kernel mux, which selects PCLK.
  EXPECT_EQ(g0.console.clock, "Usart2Clock");
  EXPECT_EQ(g0.console.clockHz, 64000000);
  EXPECT_EQ(g0.console.enableRegister, 0x4002103C);
  EXPECT_EQ(g0.console.enableBit, 17);
  EXPECT_EQ(g0.console.alternateFunction, 1);
  EXPECT_EQ(g0.console.tx.portBase, 0x50000000);
  EXPECT_EQ(g0.console.tx.enableRegister, 0x40021034);
  EXPECT_EQ(g0.console.tx.bit, 2);
  EXPECT_EQ(g0.console.rx.bit, 3);
  // With the ST-LINK snapped off there is no USB serial port.
  auto bare = resolver.resolve("STM32G0", "NucleoG0B1RENoStLink", &error);
  ASSERT_TRUE(bare.has_value()) << error;
  strd::Stm32Board b;
  ASSERT_TRUE(strd::resolveStm32Board(*bare, b, error)) << error;
  EXPECT_FALSE(b.console.present);
  EXPECT_EQ(b.clock.coreHz, 64000000);

  // A crystal: 8 MHz / 8 * 336 / 2.
  strd::Stm32Board crystal;
  ASSERT_TRUE(resolve("CrystalF4", crystal, error)) << error;
  EXPECT_EQ(crystal.clock.tree.node("PllSource")->selected, "Hse");
  EXPECT_EQ(crystal.clock.coreHz, 168000000);

  // A slower AHB is fine once `clock` says so, and needs fewer wait states.
  strd::Stm32Board half;
  ASSERT_TRUE(resolve("HalfAhbClock", half, error)) << error;
  EXPECT_TRUE(std::any_of(half.clock.start.operations.begin(),
                          half.clock.start.operations.end(), [](const auto &op) {
                            return op.reason ==
                                   "flash: 2 wait states for 84 MHz at vdd 3 V";
                          }));

  // What the hardware can't do is an error naming the board and the limit.
  strd::Stm32Board bad;
  EXPECT_FALSE(resolve("FastF4", bad, error));
  EXPECT_NE(error.find("FastF4: Sysclk is 200 MHz, above its max of 168 MHz"),
            std::string::npos)
      << error;
  EXPECT_FALSE(resolve("SlowApb", bad, error));
  EXPECT_NE(error.find("Pclk1 is 84 MHz, above its max of 42 MHz"),
            std::string::npos)
      << error;
  EXPECT_FALSE(resolve("HalfAhb", bad, error));
  EXPECT_NE(error.find("set clock: 84000000"), std::string::npos) << error;
  // Without clock it is the tree's: 84 MHz.
  strd::Stm32Board derived;
  ASSERT_TRUE(resolve("HalfAhbNoClock", derived, error)) << error;
  EXPECT_EQ(derived.clock.coreHz, 84000000);
  auto fastG0 = resolver.resolve("STM32G0", "FastG0", &error);
  ASSERT_TRUE(fastG0.has_value()) << error;
  EXPECT_FALSE(strd::resolveStm32Board(*fastG0, bad, error));
  EXPECT_NE(error.find("FastG0: PllR is 80 MHz, above its max of 64 MHz"),
            std::string::npos)
      << error;
  EXPECT_FALSE(resolve("NoSuchUart", bad, error));
  EXPECT_NE(error.find("USART9 is not in the device's peripherals"),
            std::string::npos)
      << error;
  // 168 MHz / 16 = 10.5 MHz still runs 115200 baud; the check names the clock.
  ASSERT_TRUE(resolve("SlowConsole", bad, error)) << error;
  EXPECT_EQ(bad.console.clockHz, 10500000);

  std::filesystem::remove_all(dir, ec);
}
