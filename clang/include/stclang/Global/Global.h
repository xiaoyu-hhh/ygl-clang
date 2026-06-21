#ifndef STCLANG_GLOBAL_H
#define STCLANG_GLOBAL_H

#include <string>
#include <unordered_set>

#include "clang/Driver/Action.h"
#include "clang/Driver/InputInfo.h"
#include "clang/AST/Decl.h"
#include "stclang/ASTSupport/ASTGlobal.h"

namespace stclang {

enum class RunMode {
  Test,
  Client,
  Origin
};

enum class STClang {
  ON,
  OFF
};

class Global {
public:
  long long NormalTimeMs = 0;
  long long LookUpTimeUs = 0;
  long long LookupTimes = 0;
  long long CLookupTimes = 0;
  long long CppLookupTimes = 0;
  long long OtherLookupTimes = 0;

  RunMode runMode = RunMode::Origin;

  STClang Mode = STClang::OFF;

  std::string inputFile = "";
  std::string inputPath = "";
  std::string project = "";

  std::string outputFile = "";
  std::string outputPath = "";

  std::string currentPath = "";
  std::string workPath = "";

  Global() {}
  Global(const Global &) = delete;
  Global &operator=(const Global &) = delete;

  static Global &getInstance() {
    static Global instance;
    return instance;
  }

  void init(const clang::driver::Action::ActionClass &kind,
                const std::vector<clang::driver::InputInfo> &inputInfos,
                const std::vector<std::string> &outputFilenames,
                const llvm::SmallVector<const char *, 128> &originalArgv);

  void saveUsedFuncs();

  bool loadUsedFuncs();

  void DumpLogs();

};

} // namespace stclang

#endif // STCLANG_GLOBAL_H
