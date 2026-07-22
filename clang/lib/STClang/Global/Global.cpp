#include "stclang/Global/Global.h"

#include "../../../../lld/ELF/SyntheticSections.h"
#include "illvm/Support/FileSystem.h"

#include "clang/Sema/Lookup.h"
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
    llvm::errs() << "exit";
    runMode = RunMode::Origin;
    return;
  }
  const char* RunModeStr = std::getenv("RunMode");
  std::string RunMode = RunModeStr ? RunModeStr : "";
  if (RunMode != "") {
    if (RunMode == "Test")
      runMode = RunMode::Test;
    else if (RunMode == "Client")
      runMode = RunMode::Client;
    else
      runMode = RunMode::Origin;
  }
  else {
    runMode = RunMode::Origin;
    return;
  }
  const char* STClangStr = std::getenv("STClang");
  std::string STClang = STClangStr ? STClangStr : "";
  if (STClang == "Master")
    Mode = STClang::Master;
  else if (STClang == "Client")
    Mode = STClang::Client;
  else
    Mode = STClang::Origin;


  NormalTimeMs = 0;
  LookupTimeUs = 0;
  LookupTimes = 0;
  idToDeclMap.clear();

  currentPath = illvm::FileSystem::getCurrentPath();
  inputFile = inputPath = inputInfos[0].getFilename();
  // inputPath = illvm::FileSystem::linkPath(currentPath,inputInfos[0].getFilename());
  outputFile = outputFilenames[0];
  outputPath = illvm::FileSystem::linkPath(currentPath,outputFilenames[0]);


  const char *ProjectStr = std::getenv("Project");
  project = ProjectStr ? ProjectStr : "";

  workPath = inputPath + ".Info";

}

// Compile state
void Global::saveLookupResults() {
  if (workPath.empty())
    return;

  if (auto err = illvm::FileSystem::mkdir(workPath,true)) {
    llvm::errs() << workPath << "\n";
    llvm::consumeError(std::move(err));
    return;
  }

  std::ostringstream oss;

  // Dump the idToDeclMap: ID -> Decl info
  oss << "=== idToDeclMap (" << idToDeclMap.size() << " entries) ===\n";
  auto &astGlobal = stclang::ASTGlobal::getInstance();
  for (const auto &[id, decl] : idToDeclMap) {
    oss << id << " -> " << astGlobal.dumpDecl(decl) << "\n";
  }
  oss << "\n";

  // Original LookupResults
  for (const auto &elem : LookupResults) {
    oss << elem << "\n";
  }

  std::string path = illvm::FileSystem::linkPath(workPath,"LookUpResults.txt");
  std::ofstream ofs(path);
  if (!ofs.is_open()) {
    llvm::errs() << "cant open " << path << "\n";
    return;
  }
  std::string content = oss.str();
  ofs << content;
  ofs.close();
}

// Info that can be used
void Global::saveLookupCache() {
  if (workPath.empty()) return;

  if (auto err = illvm::FileSystem::mkdir(workPath,true)) {
    llvm::errs() << workPath << "\n";
    llvm::consumeError(std::move(err));
    return;
  }
  std::string path = illvm::FileSystem::linkPath(workPath, "LookupCache.txt");
  std::ofstream ofs(path);
  if (!ofs.is_open()) return;
  for (const auto elem : invalid_CppLookupName) {
    ofs << elem << "\n";
  }
  ofs.close();
  //
  // std::string path2 = illvm::FileSystem::linkPath(workPath, "LookupCache2.txt");
  // std::ofstream ofs2(path2);
  // if (!ofs2.is_open()) return;
  // for (const auto &[key, ids] : LookupCache) {
  //   ofs2 << key << ":";
  //   for (size_t i = 0; i < ids.size(); ++i) {
  //     if (i > 0) ofs2 << ",";
  //     ofs2 << ids[i];
  //   }
  //   ofs2 << "\n";
  // }
  // ofs2.close();
  // std::string path3 = illvm::FileSystem::linkPath(workPath, "LookupCache3.txt");
  // std::ofstream ofs3(path3);
  // if (!ofs3.is_open()) return;
  // for (const auto elem : valid_CppLookupName_local) {
  //   ofs3 << elem << "\n";
  // }
  // ofs3.close();

  // std::string path4 = illvm::FileSystem::linkPath(workPath, "LookupCache4.txt");
  // std::ofstream ofs4(path4);
  // if (!ofs4.is_open()) return;
  // for (const auto elem : valid_CppLookupName_global) {
  //   ofs4 << elem << "\n";
  // }
  // ofs4.close();
}


bool Global::loadLookupCache() {
  if (workPath.empty()) return false;
  std::string line;

  std::string path = illvm::FileSystem::linkPath(workPath, "LookupCache.txt");
  std::ifstream ifs(path);
  if (!ifs.is_open()) return false;
  while (std::getline(ifs, line)) {
    if (line.empty()) continue;
    invalid_CppLookupName.insert(std::stoll(line));
  }

  // std::string path3 = illvm::FileSystem::linkPath(workPath, "LookupCache3.txt");
  // std::ifstream ifs3(path3);
  // if (!ifs3.is_open()) return false;
  // while (std::getline(ifs3, line)) {
  //   if (line.empty()) continue;
  //   valid_CppLookupName_local.insert(std::stoll(line));
  // }

  // std::string path4 = illvm::FileSystem::linkPath(workPath, "LookupCache4.txt");
  // std::ifstream ifs4(path4);
  // if (!ifs4.is_open()) return false;
  // while (std::getline(ifs4, line)) {
  //   if (line.empty()) continue;
  //   valid_CppLookupName_global.insert(std::stoll(line));
  // }

  //
  // std::string path2 = illvm::FileSystem::linkPath(workPath, "LookupCache2.txt");
  // std::ifstream ifs2(path2);
  // if (!ifs2.is_open()) return false;
  // LookupCache.clear();
  // // llvm::errs() << "log:\n";
  // // for (auto elem:invalid_CppLookupName) {
  // //   llvm::errs() << elem << "\n";
  // // }
  // while (std::getline(ifs2, line)) {
  //   if (line.empty()) continue;
  //   // Format: "line:col:id1,id2,..."
  //   size_t lastColon = line.rfind(':');
  //   if (lastColon == std::string::npos) continue;
  //   std::string key = line.substr(0, lastColon);
  //   std::string idsStr = line.substr(lastColon + 1);
  //   std::vector<int64_t> ids;
  //   size_t pos = 0;
  //   while (pos < idsStr.size()) {
  //     size_t comma = idsStr.find(',', pos);
  //     std::string num = idsStr.substr(pos, comma - pos);
  //     if (!num.empty()) ids.push_back(std::stoll(num));
  //     if (comma == std::string::npos) break;
  //     pos = comma + 1;
  //   }
  //   LookupCache[key] = std::move(ids);
  // }
  // ifs2.close();
  return true;
}

static long long mergeAndCalculateTime(
    std::vector<TimeInterval> Intervals) {

  if (Intervals.empty())
    return 0;

  std::sort(Intervals.begin(), Intervals.end());

  long long TotalTimeUs = 0;

  long long CurStart = Intervals[0].startTsUs;
  long long CurEnd = Intervals[0].endTsUs;

  for (size_t I = 1; I < Intervals.size(); ++I) {
    const auto &Interval = Intervals[I];

    // 有重叠
    if (Interval.startTsUs <= CurEnd) {
      CurEnd = std::max(CurEnd, Interval.endTsUs);
    } else {
      // 当前区间结束
      TotalTimeUs += CurEnd - CurStart;

      CurStart = Interval.startTsUs;
      CurEnd = Interval.endTsUs;
    }
  }

  // 最后一个区间
  TotalTimeUs += CurEnd - CurStart;

  return TotalTimeUs;
}

void Global::DumpLogs() {

  std::string result = "/root/graduation_design/ibenchmark/" + project + "/CompileLogs";

  llvm::json::Object root;
  root["MasterTimeMs"] = MasterTimeMs;
  root["NormalTimeMs"] = NormalTimeMs;
  root["ClientTimeMs"] = ClientTimeMs;
  root["LookupTimeUs"] = mergeAndCalculateTime(LookupTimeIntervals);
  root["LookupTimes"] = LookupTimes;
  root["CacheEntries"] = static_cast<long long>(LookupCache.size());
  root["inputFilePath"] = inputPath;
  root["OutputFilePath"] = outputPath;

  root["invalid_CppLookupName_times"] = invalid_CppLookupName_times;
  root["valid_CppLookupName_times"] = valid_CppLookupName_times;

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

void Global::registerDecl(clang::Decl *D) {
  if (Mode == STClang::Origin) return;
  int64_t id = D->getID();
  if (idToDeclMap.count(id)) {
    llvm::errs() << "redundant id\n";
    llvm::errs() << stclang::ASTGlobal::getInstance().dumpDecl(D) << "\n" << stclang::ASTGlobal::getInstance().dumpDecl(idToDeclMap[id]);
  }
  idToDeclMap[id] = D;
}

clang::Decl* Global::getDeclByID(int64_t id) const {
  auto it = idToDeclMap.find(id);
  return (it != idToDeclMap.end()) ? it->second : nullptr;
}

bool Global::hasID(int64_t id) const {
  return idToDeclMap.find(id) != idToDeclMap.end();
}

size_t Global::getRegisteredDeclCount() const {
  return idToDeclMap.size();
}

std::string Global::buildLookupKey(clang::LookupResult &R) {
  auto &SM = R.getSema().getSourceManager();
  auto PL = SM.getPresumedLoc(R.getNameLoc());
  if (PL.isInvalid()) return "";
  // Template instantiation context: walk full parent chain of CurContext
  std::string ctx;
  clang::DeclContext *DC = R.getSema().CurContext;
  while (DC && !DC->isTranslationUnit()) {
    if (auto *ND = llvm::dyn_cast<clang::NamedDecl>(DC)) {
      std::string m = stclang::ASTGlobal::getInstance().getMangledName(ND);
      if (!m.empty())
        ctx = ":" + m + ctx;
    }
    DC = DC->getParent();
  }
  return std::to_string(PL.getLine()) + ":" + std::to_string(PL.getColumn())
       + ":" + R.getLookupName().getAsString()
       + ":" + std::to_string(static_cast<int>(R.getLookupKind()))
       + ctx;
}

bool Global::replayLookup(const std::string &key, clang::LookupResult &R) {
  auto it = LookupCache.find(key);
  if (it == LookupCache.end()) return false;
  // Verify all IDs are available before adding any
  for (int64_t id : it->second) {
    auto *D = getDeclByID(id);
    if (!D) return false;
    if (!llvm::isa<clang::NamedDecl>(D)) return false;
  }
  // All IDs resolved, safe to replay
  for (int64_t id : it->second) {
    auto *ND = llvm::cast<clang::NamedDecl>(getDeclByID(id));
    R.addDecl(ND);
  }
  R.resolveKind();
  return true;
}

LookupRecorder::LookupRecorder(clang::LookupResult &R, Global &g,
                               const std::string &k)
    : R(R), g(g), key(k) {}

LookupRecorder::~LookupRecorder() {
  if (g.Mode != STClang::Master || key.empty()) return;
  std::vector<int64_t> ids;
  for (clang::NamedDecl *ND : R)
    ids.push_back(ND->getID());
  if (ids.empty()) return;  // Don't cache empty results
  // if (g.LookupCache.count(key)) {
  //   llvm::errs() << "[STClang] Dup key=" << key << "\n";
  //   llvm::errs() << "  cached:";
  //   for (auto id : g.LookupCache[key])
  //     llvm::errs() << " " << id;
  //   llvm::errs() << "\n  new:";
  //   for (auto id : ids)
  //     llvm::errs() << " " << id;
  //   llvm::errs() << "\n";
  // }
  g.LookupCache[key] = std::move(ids);
}

} // namespace stclang

//===----------------------------------------------------------------------===//
// STClang Decl registration hook.
// Called from the Decl constructor (DeclBase.h) for every parsed Decl.
// Builds the reverse ID→Decl* map in Global.
// Declared as extern in clang:: namespace (DeclBase.h:85).
//===----------------------------------------------------------------------===//
namespace clang {
void __stclang_register_decl(const Decl *D) {
  auto &global = stclang::Global::getInstance();
  if (global.Mode == stclang::STClang::Origin)
    return;
  if (D->getKind() == Decl::TranslationUnit)
    return;
  global.registerDecl(const_cast<Decl *>(D));
}
} // namespace clang


