//===--- ASTGlobal.h - STClang AST global data -----------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===/
//
// STClang AST global data.
// This module was originally part of Utils. However, when link to llvm, it will
// introduce AST dependency for the llvm citizens that do not need
// AST dependency. Therefore, we decouple ASTUtils from Utils.
//
//===----------------------------------------------------------------------===/

#ifndef STCLANG_ASTGLOBAL_H
#define STCLANG_ASTGLOBAL_H

#include <memory>
#include <string>

#include "clang/AST/Mangle.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Sema/Sema.h"
#include "illvm/Support/Interval.h"
#include "illvm/Support/FileSystem.h"
#include <fstream>

namespace stclang {

class ASTGlobal {
private:

  clang::Sema *sema = nullptr;

  // Mangled name generator.
  std::unique_ptr<clang::ASTNameGenerator> astNameGenerator = nullptr;

  ASTGlobal() = default;

public:
  ASTGlobal(const ASTGlobal &) = delete;
  ASTGlobal &operator=(const ASTGlobal &) = delete;

  static ASTGlobal &getInstance() {
    static ASTGlobal instance;
    return instance;
  }

  void init(clang::Sema *_sema);

  clang::Sema &getSema() {
    assert(sema != nullptr);
    return *sema;
  }

  const clang::ASTContext &getContext() const {
    assert(sema != nullptr);
    return sema->getASTContext();
  }

  const clang::SourceManager &getSourceManager() const {
    assert(sema != nullptr);
    return sema->getSourceManager();
  }

  const clang::LangOptions &getLangOpts() const {
    assert(sema != nullptr);
    return sema->getLangOpts();
  }

  std::string getMangledName(const clang::NamedDecl *decl) const;

  illvm::SourceInterval getDeclSourceInterval(const clang::Decl *decl) const;

  std::string dumpDecl(const clang::Decl *decl) const;


  bool isMainFileDecl(const clang::Decl *decl) const {
    const auto loc = decl->getLocation();
    return loc.isValid() && getSourceManager().isInMainFile(loc);
  }

  const char* dumpOriginalCode(const clang::SourceLocation &loc) const {
    return getSourceManager().getCharacterData(loc);
  }

  static bool hasAutoReturn(const clang::FunctionDecl *FD) {
    const clang::QualType RT = FD->getReturnType();
    const clang::Type *T = RT.getTypePtr();

    if (llvm::dyn_cast<clang::AutoType>(T) != nullptr) {
      return true;
    }

    if (const clang::DeducedType *DT = T->getContainedDeducedType()) {
      if (llvm::isa<clang::AutoType>(DT)) {
        return true;
      }
    }

    return false;
  }


};

} // namespace stclang

#endif // STCLANG_ASTGLOBAL_H
