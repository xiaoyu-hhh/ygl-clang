//===--- SideEffectAnalysis.h - STClang side-effect analysis ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the SideEffectAnalyzer, which uses RecursiveASTVisitor
// to traverse all declarations in a translation unit and identify pure
// (side-effect-free) functions.
//
// Uses TraverseDecl to recursively collect FunctionDecls from the entire TU
// (including those nested inside classes/namespaces), then performs two-pass
// body analysis to determine which functions are pure.
//
//===----------------------------------------------------------------------===//

#ifndef STCLANG_SIDEEFFECTANALYSIS_H
#define STCLANG_SIDEEFFECTANALYSIS_H

#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "llvm/ADT/DenseSet.h"
#include <string>
#include <vector>

namespace stclang {

class ASTGlobal;

/// Information record for a single pure (side-effect-free) function.
struct PureFunctionInfo {
  std::string mangledName;                // Unique mangled identifier
  std::string qualifiedName;              // Human-readable function name
  std::string sourceFile;                 // Source file path containing this function
  std::vector<std::string> paramTypes;    // Canonical type strings of parameters
  std::string returnType;                 // Canonical return type string
};

/// RecursiveASTVisitor that collects FunctionDecls via TraverseDecl,
/// then analyzes each to identify pure functions.
class SideEffectAnalyzer
    : public clang::RecursiveASTVisitor<SideEffectAnalyzer> {
public:
  /// Run side-effect analysis on an entire translation unit.
  static void analyzeTranslationUnit(clang::ASTContext &Ctx);

  // === TraverseDecl — collect FunctionDecls ===

  bool TraverseDecl(clang::Decl *decl);

  // === Visitor overrides for body analysis (public for CRTP) ===

  bool VisitBinaryOperator(clang::BinaryOperator *BO);
  bool VisitUnaryOperator(clang::UnaryOperator *UO);
  bool VisitCallExpr(clang::CallExpr *CE);
  bool VisitCXXNewExpr(clang::CXXNewExpr *NE);
  bool VisitCXXDeleteExpr(clang::CXXDeleteExpr *DE);
  bool VisitCXXThrowExpr(clang::CXXThrowExpr *TE);
  bool VisitAsmStmt(clang::AsmStmt *AS);
  bool VisitAtomicExpr(clang::AtomicExpr *AE);

  /// Collected FunctionDecl candidates for purity analysis.
  std::vector<const clang::FunctionDecl *> candidateFuncs;

private:
  explicit SideEffectAnalyzer(clang::ASTContext &Ctx,
                              const llvm::DenseSet<const clang::FunctionDecl *> *PureSet = nullptr);

  bool markImpure();

  static bool isFunctionPure(clang::ASTContext &Ctx,
                             const clang::FunctionDecl *FD,
                             const llvm::DenseSet<const clang::FunctionDecl *> *PureSet);

  static bool isKnownPure(const clang::FunctionDecl *Callee,
                          const llvm::DenseSet<const clang::FunctionDecl *> *PureSet);

  static std::string getTypeString(clang::QualType QT);

  static void recordPureFunction(const clang::FunctionDecl *FD,
                                 const clang::ASTContext &Ctx,
                                 std::vector<PureFunctionInfo> &Results);

  static void dumpResults(const std::vector<PureFunctionInfo> &Results,
                          const std::string &sourceFile);

  clang::ASTContext &Ctx;
  const ASTGlobal &astGlobal;
  bool pure = true;
  const llvm::DenseSet<const clang::FunctionDecl *> *KnownPureSet = nullptr;
};

} // namespace stclang

#endif // STCLANG_SIDEEFFECTANALYSIS_H
