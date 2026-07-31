set(LLVM_LINK_COMPONENTS
  Option
  ProfileData
  ILLVMSupport
  )

add_clang_library(clangSTClangSideEffect
  SideEffectAnalysis.cpp

  DEPENDS
  ClangDriverOptions

  LINK_LIBS
  clangBasic
  clangAST
  clangSTClangASTSupport
  clangSTClangGlobal
  ${system_libs}
)
