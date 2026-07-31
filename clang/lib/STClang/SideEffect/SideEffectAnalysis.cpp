//===--- SideEffectAnalysis.cpp - STClang side-effect analysis -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the SideEffectAnalyzer, a RecursiveASTVisitor that
// analyzes function bodies to identify pure (side-effect-free) functions.
//
// Uses TraverseDecl (matching AllFuncDeclVisitor pattern) to collect all
// FunctionDecls recursively, then performs two-pass body analysis.
//
//===----------------------------------------------------------------------===//

#include "stclang/SideEffect/SideEffectAnalysis.h"
#include "stclang/ASTSupport/ASTGlobal.h"
#include "stclang/Global/Global.h"
#include "illvm/Support/FileSystem.h"

#include "clang/AST/ExprCXX.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Path.h"
#include <fstream>
#include <set>

namespace stclang {

//===----------------------------------------------------------------------===//
// Constructor
//===----------------------------------------------------------------------===//

SideEffectAnalyzer::SideEffectAnalyzer(
    clang::ASTContext &Ctx,
    const llvm::DenseSet<const clang::FunctionDecl *> *PureSet)
    : Ctx(Ctx), astGlobal(ASTGlobal::getInstance()), KnownPureSet(PureSet) {}

//===----------------------------------------------------------------------===//
// TraverseDecl — collect FunctionDecls for purity analysis
//===----------------------------------------------------------------------===//

/// Returns true if a FunctionDecl should be analyzed for purity.
static bool shouldAnalyze(const clang::FunctionDecl *FD) {
  if (!FD)
    return false;
  if (FD->isImplicit())
    return false;
  if (!FD->hasBody())
    return false;
  // Skip uninstantiated templates (no concrete types to analyze)
  if (FD->isTemplated())
    return false;
  return true;
}

bool SideEffectAnalyzer::TraverseDecl(clang::Decl *decl) {
  if (!decl)
    return true;

  // Intercept FunctionDecl: collect candidates for purity analysis
  if (const auto *funcDecl = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
    if (shouldAnalyze(funcDecl)) {
      candidateFuncs.push_back(funcDecl);
    }
  }

  // Skip recursing into function bodies (local-scope declarations)
  if (llvm::isa<clang::FunctionDecl>(decl) ||
      llvm::isa<clang::VarDecl>(decl) ||
      llvm::isa<clang::FieldDecl>(decl)) {
    return true;
  }

  // Continue traversing namespaces, classes, etc.
  return RecursiveASTVisitor::TraverseDecl(decl);
}

//===----------------------------------------------------------------------===//
// markImpure — called when a side effect is detected
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::markImpure() {
  pure = false;
  return false; // halt traversal of this branch
}

//===----------------------------------------------------------------------===//
// Visitor: BinaryOperator — detect memory writes
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::VisitBinaryOperator(clang::BinaryOperator *BO) {
  if (!BO->isAssignmentOp() && !BO->isCompoundAssignmentOp())
    return true;

  clang::Expr *LHS = BO->getLHS()->IgnoreParenImpCasts();

  // Case 1: writing to a named local variable (e.g., x = 5)
  if (auto *DRE = llvm::dyn_cast<clang::DeclRefExpr>(LHS)) {
    if (auto *VD = llvm::dyn_cast<clang::VarDecl>(DRE->getDecl())) {
      if (VD->hasLocalStorage() && !VD->getType()->isReferenceType())
        return true; // local variable write — not a side effect
      return markImpure(); // global/static/reference
    }
    if (auto *PD = llvm::dyn_cast<clang::ParmVarDecl>(DRE->getDecl())) {
      if (!PD->getType()->isPointerType() && !PD->getType()->isReferenceType())
        return true; // value parameter — not a side effect
      return markImpure(); // pointer/reference parameter
    }
    return markImpure();
  }

  // Case 2: writing through pointer dereference (*ptr = ...)
  if (llvm::isa<clang::UnaryOperator>(LHS) &&
      llvm::cast<clang::UnaryOperator>(LHS)->getOpcode() == clang::UO_Deref)
    return markImpure();

  // Case 3: writing to a member (obj.field = ... or ptr->field = ...)
  if (auto *ME = llvm::dyn_cast<clang::MemberExpr>(LHS)) {
    clang::Expr *Base = ME->getBase()->IgnoreParenImpCasts();
    if (auto *DRE = llvm::dyn_cast<clang::DeclRefExpr>(Base)) {
      if (auto *VD = llvm::dyn_cast<clang::VarDecl>(DRE->getDecl())) {
        if (VD->hasLocalStorage() && !VD->getType()->isReferenceType() &&
            !VD->getType()->isPointerType())
          return true; // local struct field write — not a side effect
      }
    }
    return markImpure();
  }

  // Case 4: array subscript (arr[i] = ...)
  if (auto *ASE = llvm::dyn_cast<clang::ArraySubscriptExpr>(LHS)) {
    clang::Expr *Base = ASE->getBase()->IgnoreParenImpCasts();
    if (auto *DRE = llvm::dyn_cast<clang::DeclRefExpr>(Base)) {
      if (auto *VD = llvm::dyn_cast<clang::VarDecl>(DRE->getDecl())) {
        if (VD->hasLocalStorage() && !VD->getType()->isPointerType() &&
            !VD->getType()->isReferenceType())
          return true; // local array write — not a side effect
      }
    }
    return markImpure();
  }

  return markImpure();
}

//===----------------------------------------------------------------------===//
// Visitor: UnaryOperator — increment/decrement
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::VisitUnaryOperator(clang::UnaryOperator *UO) {
  if (UO->isIncrementDecrementOp()) {
    clang::Expr *Sub = UO->getSubExpr()->IgnoreParenImpCasts();
    if (auto *DRE = llvm::dyn_cast<clang::DeclRefExpr>(Sub)) {
      if (auto *VD = llvm::dyn_cast<clang::VarDecl>(DRE->getDecl())) {
        if (VD->hasLocalStorage() && !VD->getType()->isReferenceType())
          return true;
      }
      if (auto *PD = llvm::dyn_cast<clang::ParmVarDecl>(DRE->getDecl())) {
        if (!PD->getType()->isPointerType() && !PD->getType()->isReferenceType())
          return true;
      }
    }
    return markImpure();
  }
  return true;
}

//===----------------------------------------------------------------------===//
// Visitor: CallExpr — check callee purity
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::VisitCallExpr(clang::CallExpr *CE) {
  const clang::FunctionDecl *Callee = nullptr;

  if (auto *CalleeDecl = CE->getCalleeDecl())
    Callee = llvm::dyn_cast<clang::FunctionDecl>(CalleeDecl);

  if (!Callee)
    return markImpure();

  // Check 1: Known-pure from analysis
  if (isKnownPure(Callee, KnownPureSet))
    return true;

  // Check 2: GCC __attribute__((const)) or __attribute__((pure))
  if (Callee->hasAttr<clang::ConstAttr>() || Callee->hasAttr<clang::PureAttr>())
    return true;

  // Check 3: Builtin functions known to be pure/const
  unsigned BuiltinID = Callee->getBuiltinID();
  if (BuiltinID != 0) {
    const clang::Builtin::Context &BuiltinInfo = Ctx.BuiltinInfo;
    if (BuiltinInfo.isConst(BuiltinID) || BuiltinInfo.isPure(BuiltinID))
      return true;
  }

  return markImpure();
}

//===----------------------------------------------------------------------===//
// Visitor: always-impure expression types
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::VisitCXXNewExpr(clang::CXXNewExpr *NE)  { return markImpure(); }
bool SideEffectAnalyzer::VisitCXXDeleteExpr(clang::CXXDeleteExpr *DE) { return markImpure(); }
bool SideEffectAnalyzer::VisitCXXThrowExpr(clang::CXXThrowExpr *TE)   { return markImpure(); }
bool SideEffectAnalyzer::VisitAsmStmt(clang::AsmStmt *AS)             { return markImpure(); }
bool SideEffectAnalyzer::VisitAtomicExpr(clang::AtomicExpr *AE)       { return markImpure(); }

//===----------------------------------------------------------------------===//
// isKnownPure — check if a function decl is in the known-pure set
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::isKnownPure(
    const clang::FunctionDecl *Callee,
    const llvm::DenseSet<const clang::FunctionDecl *> *PureSet) {
  if (!PureSet || !Callee)
    return false;
  return PureSet->count(Callee->getCanonicalDecl()) > 0;
}

//===----------------------------------------------------------------------===//
// isFunctionPure — check a single function body for side effects
//===----------------------------------------------------------------------===//

bool SideEffectAnalyzer::isFunctionPure(
    clang::ASTContext &Ctx, const clang::FunctionDecl *FD,
    const llvm::DenseSet<const clang::FunctionDecl *> *PureSet) {
  if (!FD->hasBody())
    return false;

  const clang::Stmt *Body = FD->getBody();
  if (!Body)
    return false;

  SideEffectAnalyzer Analyzer(Ctx, PureSet);
  Analyzer.TraverseStmt(const_cast<clang::Stmt *>(Body));
  return Analyzer.pure;
}

//===----------------------------------------------------------------------===//
// getTypeString — canonical type string from QualType
//===----------------------------------------------------------------------===//

std::string SideEffectAnalyzer::getTypeString(clang::QualType QT) {
  if (QT.isNull())
    return "void";
  return QT.getCanonicalType().getAsString();
}

//===----------------------------------------------------------------------===//
// getSourceFilePath — extract the source file path for a declaration
//===----------------------------------------------------------------------===//

static std::string getSourceFilePath(const clang::Decl *D,
                                     const clang::SourceManager &SM) {
  clang::SourceLocation Loc = D->getLocation();
  if (Loc.isInvalid())
    return "<unknown>";

  clang::FileID FID = SM.getFileID(Loc);
  if (FID.isInvalid())
    return "<unknown>";

  const clang::FileEntry *FE = SM.getFileEntryForID(FID);
  if (!FE)
    return "<unknown>";

  return FE->tryGetRealPathName().str();
}

//===----------------------------------------------------------------------===//
// recordPureFunction — gather info for one pure function
//===----------------------------------------------------------------------===//

void SideEffectAnalyzer::recordPureFunction(
    const clang::FunctionDecl *FD, const clang::ASTContext &Ctx,
    std::vector<PureFunctionInfo> &Results) {

  PureFunctionInfo Info;

  // Mangled name via ASTGlobal
  Info.mangledName = ASTGlobal::getInstance().getMangledName(FD);
  if (Info.mangledName.empty())
    Info.mangledName = FD->getQualifiedNameAsString();

  Info.qualifiedName = FD->getQualifiedNameAsString();
  Info.sourceFile = getSourceFilePath(FD, ASTGlobal::getInstance().getSourceManager());
  Info.returnType = getTypeString(FD->getReturnType());

  for (const clang::ParmVarDecl *Param : FD->parameters())
    Info.paramTypes.push_back(getTypeString(Param->getType()));

  Results.push_back(std::move(Info));
}

//===----------------------------------------------------------------------===//
// dumpResults — write per-file JSON + update aggregated summary
//===----------------------------------------------------------------------===//

static std::string sanitizeFilename(const std::string &Path) {
  std::string Result;
  for (char C : Path) {
    if (C == '/' || C == '\\' || C == ':')
      Result += '_';
    else
      Result += C;
  }
  return Result;
}

static llvm::json::Object readExistingJSON(const std::string &FilePath) {
  std::ifstream IFS(FilePath);
  if (!IFS.is_open())
    return llvm::json::Object();

  std::string Content((std::istreambuf_iterator<char>(IFS)),
                       std::istreambuf_iterator<char>());
  IFS.close();

  if (Content.empty())
    return llvm::json::Object();

  auto Val = llvm::json::parse(Content);
  if (!Val || !Val->getAsObject())
    return llvm::json::Object();

  return *Val->getAsObject();
}

void SideEffectAnalyzer::dumpResults(
    const std::vector<PureFunctionInfo> &Results,
    const std::string &sourceFile) {

  std::string baseDir = "/root/SymbolTable/llvm-project/PureFunctions";

  // Create output directories (mkdir is non-recursive, create parents first)
  if (auto Err = illvm::FileSystem::mkdir(baseDir, true))
    llvm::consumeError(std::move(Err));

  std::string byFileDir = illvm::FileSystem::linkPath(baseDir, "by_file");
  if (auto Err = illvm::FileSystem::mkdir(byFileDir, true)) {
    llvm::consumeError(std::move(Err));
    return;
  }

  // ---- 1. Skip if TU source file is not under the project root ----
  std::string projectRoot = "/root/SymbolTable/llvm-project/";
  if (sourceFile.rfind(projectRoot, 0) != 0)
    return;

  // Filter: only keep pure functions from within the project
  std::vector<const PureFunctionInfo *> projectFuncs;
  for (const auto &Info : Results) {
    if (Info.sourceFile.rfind(projectRoot, 0) == 0)
      projectFuncs.push_back(&Info);
  }

  // ---- 2. Write per-file record ----
  bool SKIP_EMPTY = true; // 注释掉这行可调试：空文件也输出
  if (SKIP_EMPTY && projectFuncs.empty())
    return;

  std::string perFilePath =
      illvm::FileSystem::linkPath(byFileDir, sanitizeFilename(sourceFile) + ".json");

  auto existing = readExistingJSON(perFilePath);
  llvm::json::Array fileFuncs;
  if (auto *arr = existing.getArray("pureFunctions"))
    fileFuncs = std::move(*arr);

  std::set<std::string> existingMangled;
  for (auto &v : fileFuncs)
    if (auto *obj = v.getAsObject())
      if (auto name = obj->getString("mangledName"))
        existingMangled.insert(name->str());

  for (const auto *Info : projectFuncs) {
    if (existingMangled.count(Info->mangledName))
      continue;
    llvm::json::Object FuncObj;
    FuncObj["mangledName"] = Info->mangledName;
    FuncObj["qualifiedName"] = Info->qualifiedName;
    FuncObj["sourceFile"] = Info->sourceFile;
    llvm::json::Array Params;
    for (const auto &PT : Info->paramTypes)
      Params.push_back(PT);
    FuncObj["paramTypes"] = std::move(Params);
    FuncObj["returnType"] = Info->returnType;
    fileFuncs.push_back(std::move(FuncObj));
  }

  llvm::json::Object fileRoot;
  fileRoot["sourceFile"] = sourceFile;
  fileRoot["pureFunctions"] = std::move(fileFuncs);
  fileRoot["count"] = static_cast<int64_t>(
      fileRoot.getArray("pureFunctions")->size());

  std::ofstream OFS(perFilePath);
  if (OFS.is_open()) {
    OFS << llvm::formatv("{0:2}", llvm::json::Value(std::move(fileRoot))).str() << "\n";
    OFS.close();
  }
}

//===----------------------------------------------------------------------===//
// analyzeTranslationUnit — main entry point
//===----------------------------------------------------------------------===//

void SideEffectAnalyzer::analyzeTranslationUnit(clang::ASTContext &Ctx) {
  // ---- Phase 1: Collect all FunctionDecls via TraverseDecl ----
  SideEffectAnalyzer collector(Ctx);
  collector.TraverseDecl(Ctx.getTranslationUnitDecl());

  // Extract current source file path for output
  std::string sourceFile = "<unknown>";
  if (const clang::FileEntry *FE = Ctx.getSourceManager().getFileEntryForID(
          Ctx.getSourceManager().getMainFileID())) {
    sourceFile = FE->tryGetRealPathName().str();
  }

  // ---- Phase 2: Two-pass purity analysis on candidates ----
  std::vector<PureFunctionInfo> pureResults;
  llvm::DenseSet<const clang::FunctionDecl *> pureSet;

  // Pass 1: Conservative check (no known-pure set)
  std::vector<const clang::FunctionDecl *> recheckList;
  for (const clang::FunctionDecl *FD : collector.candidateFuncs) {
    if (isFunctionPure(Ctx, FD, /*PureSet=*/nullptr)) {
      pureSet.insert(FD->getCanonicalDecl());
      recordPureFunction(FD, Ctx, pureResults);
    } else {
      recheckList.push_back(FD);
    }
  }

  // Pass 2: Re-check with known-pure set (propagates purity through call graph)
  if (!recheckList.empty() && !pureSet.empty()) {
    bool changed = true;
    while (changed) {
      changed = false;
      std::vector<const clang::FunctionDecl *> stillImpure;
      for (const clang::FunctionDecl *FD : recheckList) {
        if (isFunctionPure(Ctx, FD, &pureSet)) {
          pureSet.insert(FD->getCanonicalDecl());
          recordPureFunction(FD, Ctx, pureResults);
          changed = true;
        } else {
          stillImpure.push_back(FD);
        }
      }
      recheckList = std::move(stillImpure);
    }
  }

  // ---- Phase 3: Output (always, even if 0 results — records which files were analyzed) ----
  dumpResults(pureResults, sourceFile);
}

} // namespace stclang
