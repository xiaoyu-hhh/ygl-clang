#ifndef STCLANG_GLOBAL_H
#define STCLANG_GLOBAL_H

#include <string>
#include <unordered_map>
#include <unordered_set>

#include "clang/Driver/Action.h"
#include "clang/Driver/InputInfo.h"
#include "clang/AST/Decl.h"
#include "stclang/ASTSupport/ASTGlobal.h"
#include "illvm/Support/Time.h"

namespace clang { class LookupResult; }

namespace stclang {

enum class RunMode {
  Test,
  Client,
  Origin
};

enum class STClang {
  Master,
  Client,
  Origin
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

  std::unordered_set<long long> invalid_CppLookupName;
  long long valid_CppLookupName_times = 0;
  long long invalid_CppLookupName_times = 0;
  // std::unordered_set<long long> valid_CppLookupName_local;
  // std::unordered_set<long long> valid_CppLookupName_global;


  // ID -> Decl* reverse mapping for cross-compilation lookup caching.
  // Built automatically as Decls are constructed.
  std::unordered_map<int64_t, clang::Decl*> idToDeclMap;

  // Lookup result cache: key("line:col") -> [DeclID1, DeclID2, ...]
  // Populated in Master mode, used for replay in Client mode.
  std::unordered_map<std::string, std::vector<int64_t>> LookupCache;

  RunMode runMode = RunMode::Origin;

  STClang Mode = STClang::Origin;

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

  void saveLookupCache();
  bool loadLookupCache();

  long long MasterTimeMs = 0;
  long long ClientTimeMs = 0;

  // --- Reverse Decl ID mapping ---
  void registerDecl(clang::Decl *D);
  clang::Decl* getDeclByID(int64_t id) const;
  bool hasID(int64_t id) const;
  size_t getRegisteredDeclCount() const;

  // --- Lookup caching ---
  bool replayLookup(const std::string &key, clang::LookupResult &R);
  static std::string buildLookupKey(clang::LookupResult &R);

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

class LookupRecorder {
  clang::LookupResult &R;
  Global &g;
  std::string key;
public:
  LookupRecorder(clang::LookupResult &R, Global &g, const std::string &k);
  ~LookupRecorder();
};

} // namespace stclang

#endif // STCLANG_GLOBAL_H
