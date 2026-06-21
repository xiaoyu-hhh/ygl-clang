#include "stclang/Global/Global.h"
#include "illvm/Support/FileSystem.h"

#include "clang/Tooling/Transformer/Stencil.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Path.h"
#include <fstream>
#include <sstream>
#include "illvm/Support/Diagnostics.h"

namespace stclang {


static bool assembleJobCheck(const clang::driver::Action::ActionClass &kind) {
  return kind == clang::driver::Action::AssembleJobClass;
}

void Global::init(const clang::driver::Action::ActionClass &kind,
                  const std::vector<clang::driver::InputInfo> &inputInfos,
                  const std::vector<std::string> &outputFilenames,
                  const llvm::SmallVector<const char *, 128> &originalArgv) {
  if (inputInfos.size() != 1 || !inputInfos[0].isFilename() ||
      outputFilenames.size() != 1 || !assembleJobCheck(kind)) {
    runMode = RunMode::Origin;
    return;
  }
  const char* RunModeStr = std::getenv("RunMode");
  std::string RunMode = RunModeStr ? RunModeStr : "";
  if (RunMode != "") {
    if (RunMode == "Test")
      runMode = RunMode::Test;
  }
  else {
    runMode = RunMode::Origin;
    return;
  }
  const char* STClangStr = std::getenv("STClang");
  std::string STClang = STClangStr ? STClangStr : "";
  if (STClang == "ON")
    Mode = STClang::ON;
  else
    Mode = STClang::OFF;


  NormalTimeMs = 0;
  LookUpTimeUs = 0;
  LookupTimes = 0;
  CLookupTimes = 0;
  CppLookupTimes = 0;
  OtherLookupTimes = 0;


  currentPath = illvm::FileSystem::getCurrentPath();
  inputFile = inputPath = inputInfos[0].getFilename();
  // inputPath = illvm::FileSystem::linkPath(currentPath,inputInfos[0].getFilename());
  outputFile = outputFilenames[0];
  outputPath = illvm::FileSystem::linkPath(currentPath,outputFilenames[0]);


  const char *ProjectStr = std::getenv("Project");
  project = ProjectStr ? ProjectStr : "";

  workPath = inputPath + ".Info";

}

void Global::DumpLogs() {

  std::string result = "/root/graduation_design/ibenchmark/" + project + "/CompileLogs";

  llvm::json::Object root;
  root["LookUpTimeUs"] = LookUpTimeUs;
  root["NormalTimeMs"] = NormalTimeMs;

  root["LookupTimes"] = LookupTimes;
  root["CLookupTimes"] = CLookupTimes;
  root["CppLookupTimes"] = CppLookupTimes;
  root["OtherLookupTimes"] = OtherLookupTimes;

  root["inputFilePath"] = inputPath;
  root["OutputFilePath"] = outputPath;


  const auto rootValue = llvm::json::Value(std::move(root));
  const auto content = llvm::formatv("{0:2}", rootValue).str();

  std::string targetfile = project + "_Logs.json";
  std::string targetPath = "";
  targetPath = illvm::FileSystem::linkPath(result,targetfile);

  if (auto err = illvm::FileSystem::mkdir(result,true)) {
    llvm::consumeError(std::move(err));
    return;
  }

  std::ofstream ofs(targetPath,std::ios::app);
  ILLVM_FCHECK(ofs.is_open(), "Can not open " + targetPath);
  ofs << content << "\n";
  ofs.close();

}

}

