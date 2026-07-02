#ifndef STCLANG_GLOBAL_H
#define STCLANG_GLOBAL_H

#include <string>
#include <unordered_set>

#include "clang/Driver/Action.h"
#include "clang/Driver/InputInfo.h"
#include "clang/AST/Decl.h"
#include "stclang/ASTSupport/ASTGlobal.h"
#include "illvm/Support/Time.h"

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

struct TimeInterval {
  long long startTsUs;
  long long endTsUs;

  TimeInterval(long long S, long long E)
      : startTsUs(S), endTsUs(E) {}

  bool operator<(const TimeInterval &other) const {
    return startTsUs < other.startTsUs;
  }
};

class Global {
public:
  long long NormalTimeMs = 0;
  long long LookupTimeUs = 0;
  long long LookupTimes = 0;

  std::vector<TimeInterval> LookupTimeIntervals;

  std::vector<std::string> LookupResults;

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

  void saveLookupResults();

  void DumpLogs();

};

class LookupTimer {
public:
  LookupTimer(Global &_global)
      : global(_global),
        Start(illvm::Time::currentTsUs()) {}

  ~LookupTimer() {
    const long long End = illvm::Time::currentTsUs();
    global.LookupTimeIntervals.emplace_back(Start,End);
  }

private:
  Global &global;
  long long Start;
};


} // namespace stclang

#endif // STCLANG_GLOBAL_H
