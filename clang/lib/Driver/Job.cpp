//===- Job.cpp - Command to Execute ---------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/Driver/Job.h"
#include "clang/Basic/LLVM.h"
#include "clang/Driver/Driver.h"
#include "clang/Driver/DriverDiagnostic.h"
#include "clang/Driver/InputInfo.h"
#include "clang/Driver/Tool.h"
#include "clang/Driver/ToolChain.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/CrashRecoveryContext.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/PrettyStackTrace.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <string>
#include <system_error>
#include <utility>

// STClang begin
#include "stclang/Global/Global.h"
#include "illvm/Support/Time.h"
#include "llvm/ADT/STLExtras.h"
#include <cstdlib>
// STClang end

using namespace clang;
using namespace driver;

Command::Command(const Action &Source, const Tool &Creator,
                 ResponseFileSupport ResponseSupport, const char *Executable,
                 const llvm::opt::ArgStringList &Arguments,
                 ArrayRef<InputInfo> Inputs, ArrayRef<InputInfo> Outputs)
    : Source(Source), Creator(Creator), ResponseSupport(ResponseSupport),
      Executable(Executable), Arguments(Arguments) {
  for (const auto &II : Inputs)
    if (II.isFilename())
      InputInfoList.push_back(II);
  for (const auto &II : Outputs)
    if (II.isFilename())
      OutputFilenames.push_back(II.getFilename());
}

/// Check if the compiler flag in question should be skipped when
/// emitting a reproducer. Also track how many arguments it has and if the
/// option is some kind of include path.
static bool skipArgs(const char *Flag, bool HaveCrashVFS, int &SkipNum,
                     bool &IsInclude) {
  SkipNum = 2;
  // These flags are all of the form -Flag <Arg> and are treated as two
  // arguments.  Therefore, we need to skip the flag and the next argument.
  bool ShouldSkip = llvm::StringSwitch<bool>(Flag)
    .Cases("-MF", "-MT", "-MQ", "-serialize-diagnostic-file", true)
    .Cases("-o", "-dependency-file", true)
    .Cases("-fdebug-compilation-dir", "-diagnostic-log-file", true)
    .Cases("-dwarf-debug-flags", "-ivfsoverlay", true)
    .Default(false);
  if (ShouldSkip)
    return true;

  // Some include flags shouldn't be skipped if we have a crash VFS
  IsInclude = llvm::StringSwitch<bool>(Flag)
    .Cases("-include", "-header-include-file", true)
    .Cases("-idirafter", "-internal-isystem", "-iwithprefix", true)
    .Cases("-internal-externc-isystem", "-iprefix", true)
    .Cases("-iwithprefixbefore", "-isystem", "-iquote", true)
    .Cases("-isysroot", "-I", "-F", "-resource-dir", true)
    .Cases("-iframework", "-include-pch", true)
    .Default(false);
  if (IsInclude)
    return !HaveCrashVFS;

  // The remaining flags are treated as a single argument.

  // These flags are all of the form -Flag and have no second argument.
  ShouldSkip = llvm::StringSwitch<bool>(Flag)
    .Cases("-M", "-MM", "-MG", "-MP", "-MD", true)
    .Case("-MMD", true)
    .Default(false);

  // Match found.
  SkipNum = 1;
  if (ShouldSkip)
    return true;

  // These flags are treated as a single argument (e.g., -F<Dir>).
  StringRef FlagRef(Flag);
  IsInclude = FlagRef.startswith("-F") || FlagRef.startswith("-I");
  if (IsInclude)
    return !HaveCrashVFS;
  if (FlagRef.startswith("-fmodules-cache-path="))
    return true;

  SkipNum = 0;
  return false;
}

void Command::writeResponseFile(raw_ostream &OS) const {
  // In a file list, we only write the set of inputs to the response file
  if (ResponseSupport.ResponseKind == ResponseFileSupport::RF_FileList) {
    for (const auto *Arg : InputFileList) {
      OS << Arg << '\n';
    }
    return;
  }

  // In regular response files, we send all arguments to the response file.
  // Wrapping all arguments in double quotes ensures that both Unix tools and
  // Windows tools understand the response file.
  for (const auto *Arg : Arguments) {
    OS << '"';

    for (; *Arg != '\0'; Arg++) {
      if (*Arg == '\"' || *Arg == '\\') {
        OS << '\\';
      }
      OS << *Arg;
    }

    OS << "\" ";
  }
}

void Command::buildArgvForResponseFile(
    llvm::SmallVectorImpl<const char *> &Out) const {
  // When not a file list, all arguments are sent to the response file.
  // This leaves us to set the argv to a single parameter, requesting the tool
  // to read the response file.
  if (ResponseSupport.ResponseKind != ResponseFileSupport::RF_FileList) {
    Out.push_back(Executable);
    Out.push_back(ResponseFileFlag.c_str());
    return;
  }

  llvm::StringSet<> Inputs;
  for (const auto *InputName : InputFileList)
    Inputs.insert(InputName);
  Out.push_back(Executable);
  // In a file list, build args vector ignoring parameters that will go in the
  // response file (elements of the InputFileList vector)
  bool FirstInput = true;
  for (const auto *Arg : Arguments) {
    if (Inputs.count(Arg) == 0) {
      Out.push_back(Arg);
    } else if (FirstInput) {
      FirstInput = false;
      Out.push_back(ResponseSupport.ResponseFlag);
      Out.push_back(ResponseFile);
    }
  }
}

/// Rewrite relative include-like flag paths to absolute ones.
static void
rewriteIncludes(const llvm::ArrayRef<const char *> &Args, size_t Idx,
                size_t NumArgs,
                llvm::SmallVectorImpl<llvm::SmallString<128>> &IncFlags) {
  using namespace llvm;
  using namespace sys;

  auto getAbsPath = [](StringRef InInc, SmallVectorImpl<char> &OutInc) -> bool {
    if (path::is_absolute(InInc)) // Nothing to do here...
      return false;
    std::error_code EC = fs::current_path(OutInc);
    if (EC)
      return false;
    path::append(OutInc, InInc);
    return true;
  };

  SmallString<128> NewInc;
  if (NumArgs == 1) {
    StringRef FlagRef(Args[Idx + NumArgs - 1]);
    assert((FlagRef.startswith("-F") || FlagRef.startswith("-I")) &&
            "Expecting -I or -F");
    StringRef Inc = FlagRef.slice(2, StringRef::npos);
    if (getAbsPath(Inc, NewInc)) {
      SmallString<128> NewArg(FlagRef.slice(0, 2));
      NewArg += NewInc;
      IncFlags.push_back(std::move(NewArg));
    }
    return;
  }

  assert(NumArgs == 2 && "Not expecting more than two arguments");
  StringRef Inc(Args[Idx + NumArgs - 1]);
  if (!getAbsPath(Inc, NewInc))
    return;
  IncFlags.push_back(SmallString<128>(Args[Idx]));
  IncFlags.push_back(std::move(NewInc));
}

void Command::Print(raw_ostream &OS, const char *Terminator, bool Quote,
                    CrashReportInfo *CrashInfo) const {
  // Always quote the exe.
  OS << ' ';
  llvm::sys::printArg(OS, Executable, /*Quote=*/true);

  ArrayRef<const char *> Args = Arguments;
  SmallVector<const char *, 128> ArgsRespFile;
  if (ResponseFile != nullptr) {
    buildArgvForResponseFile(ArgsRespFile);
    Args = ArrayRef<const char *>(ArgsRespFile).slice(1); // no executable name
  }

  bool HaveCrashVFS = CrashInfo && !CrashInfo->VFSPath.empty();
  for (size_t i = 0, e = Args.size(); i < e; ++i) {
    const char *const Arg = Args[i];

    if (CrashInfo) {
      int NumArgs = 0;
      bool IsInclude = false;
      if (skipArgs(Arg, HaveCrashVFS, NumArgs, IsInclude)) {
        i += NumArgs - 1;
        continue;
      }

      // Relative includes need to be expanded to absolute paths.
      if (HaveCrashVFS && IsInclude) {
        SmallVector<SmallString<128>, 2> NewIncFlags;
        rewriteIncludes(Args, i, NumArgs, NewIncFlags);
        if (!NewIncFlags.empty()) {
          for (auto &F : NewIncFlags) {
            OS << ' ';
            llvm::sys::printArg(OS, F.c_str(), Quote);
          }
          i += NumArgs - 1;
          continue;
        }
      }

      auto Found = llvm::find_if(InputInfoList, [&Arg](const InputInfo &II) {
        return II.getFilename() == Arg;
      });
      if (Found != InputInfoList.end() &&
          (i == 0 || StringRef(Args[i - 1]) != "-main-file-name")) {
        // Replace the input file name with the crashinfo's file name.
        OS << ' ';
        StringRef ShortName = llvm::sys::path::filename(CrashInfo->Filename);
        llvm::sys::printArg(OS, ShortName.str(), Quote);
        continue;
      }
    }

    OS << ' ';
    llvm::sys::printArg(OS, Arg, Quote);
  }

  if (CrashInfo && HaveCrashVFS) {
    OS << ' ';
    llvm::sys::printArg(OS, "-ivfsoverlay", Quote);
    OS << ' ';
    llvm::sys::printArg(OS, CrashInfo->VFSPath.str(), Quote);

    // The leftover modules from the crash are stored in
    //  <name>.cache/vfs/modules
    // Leave it untouched for pcm inspection and provide a clean/empty dir
    // path to contain the future generated module cache:
    //  <name>.cache/vfs/repro-modules
    SmallString<128> RelModCacheDir = llvm::sys::path::parent_path(
        llvm::sys::path::parent_path(CrashInfo->VFSPath));
    llvm::sys::path::append(RelModCacheDir, "repro-modules");

    std::string ModCachePath = "-fmodules-cache-path=";
    ModCachePath.append(RelModCacheDir.c_str());

    OS << ' ';
    llvm::sys::printArg(OS, ModCachePath, Quote);
  }

  if (ResponseFile != nullptr) {
    OS << "\n Arguments passed via response file:\n";
    writeResponseFile(OS);
    // Avoiding duplicated newline terminator, since FileLists are
    // newline-separated.
    if (ResponseSupport.ResponseKind != ResponseFileSupport::RF_FileList)
      OS << "\n";
    OS << " (end of response file)";
  }

  OS << Terminator;
}

void Command::setResponseFile(const char *FileName) {
  ResponseFile = FileName;
  ResponseFileFlag = ResponseSupport.ResponseFlag;
  ResponseFileFlag += FileName;
}

void Command::setEnvironment(llvm::ArrayRef<const char *> NewEnvironment) {
  Environment.reserve(NewEnvironment.size() + 1);
  Environment.assign(NewEnvironment.begin(), NewEnvironment.end());
  Environment.push_back(nullptr);
}

void Command::setRedirectFiles(
    const std::vector<std::optional<std::string>> &Redirects) {
  RedirectFiles = Redirects;
}

void Command::PrintFileNames() const {
  if (PrintInputFilenames) {
    for (const auto &Arg : InputInfoList)
      llvm::outs() << llvm::sys::path::filename(Arg.getFilename()) << "\n";
    llvm::outs().flush();
  }
}

int Command::Execute(ArrayRef<std::optional<StringRef>> Redirects,
                     std::string *ErrMsg, bool *ExecutionFailed) const {
  PrintFileNames();

  SmallVector<const char *, 128> Argv;
  if (ResponseFile == nullptr) {
    Argv.push_back(Executable);
    Argv.append(Arguments.begin(), Arguments.end());
    Argv.push_back(nullptr);
  } else {
    // If the command is too large, we need to put arguments in a response file.
    std::string RespContents;
    llvm::raw_string_ostream SS(RespContents);

    // Write file contents and build the Argv vector
    writeResponseFile(SS);
    buildArgvForResponseFile(Argv);
    Argv.push_back(nullptr);
    SS.flush();

    // Save the response file in the appropriate encoding
    if (std::error_code EC = writeFileWithEncoding(
            ResponseFile, RespContents, ResponseSupport.ResponseEncoding)) {
      if (ErrMsg)
        *ErrMsg = EC.message();
      if (ExecutionFailed)
        *ExecutionFailed = true;
      // Return -1 by convention (see llvm/include/llvm/Support/Program.h) to
      // indicate the requested executable cannot be started.
      return -1;
    }
  }

  std::optional<ArrayRef<StringRef>> Env;
  std::vector<StringRef> ArgvVectorStorage;
  if (!Environment.empty()) {
    assert(Environment.back() == nullptr &&
           "Environment vector should be null-terminated by now");
    ArgvVectorStorage = llvm::toStringRefArray(Environment.data());
    Env = ArrayRef(ArgvVectorStorage);
  }

  auto Args = llvm::toStringRefArray(Argv.data());

  // Use Job-specific redirect files if they are present.
  if (!RedirectFiles.empty()) {
    std::vector<std::optional<StringRef>> RedirectFilesOptional;
    for (const auto &Ele : RedirectFiles)
      if (Ele)
        RedirectFilesOptional.push_back(std::optional<StringRef>(*Ele));
      else
        RedirectFilesOptional.push_back(std::nullopt);

    return llvm::sys::ExecuteAndWait(Executable, Args, Env,
                                     ArrayRef(RedirectFilesOptional),
                                     /*secondsToWait=*/0, /*memoryLimit=*/0,
                                     ErrMsg, ExecutionFailed, &ProcStat);
  }

  return llvm::sys::ExecuteAndWait(Executable, Args, Env, Redirects,
                                   /*secondsToWait*/ 0, /*memoryLimit*/ 0,
                                   ErrMsg, ExecutionFailed, &ProcStat);
}

CC1Command::CC1Command(const Action &Source, const Tool &Creator,
                       ResponseFileSupport ResponseSupport,
                       const char *Executable,
                       const llvm::opt::ArgStringList &Arguments,
                       ArrayRef<InputInfo> Inputs, ArrayRef<InputInfo> Outputs)
    : Command(Source, Creator, ResponseSupport, Executable, Arguments, Inputs,
              Outputs) {
  InProcess = true;
}

void CC1Command::Print(raw_ostream &OS, const char *Terminator, bool Quote,
                       CrashReportInfo *CrashInfo) const {
  if (InProcess)
    OS << " (in-process)\n";
  Command::Print(OS, Terminator, Quote, CrashInfo);
}

// STClang begin
// AST-reuse interception.
//
// When the driver compiles a file listed in the AST_REUSE_FILES environment
// variable (comma-separated, matched by full path or basename), the regular
// in-process cc1 execution is skipped. Instead:
//   1. clangd serializes the file's AST (compiler flags are taken from
//      compile_commands.json, looked up via --compile-commands-dir), and
//   2. the driver binary compiles the serialized .ast into the .o that the
//      cc1 job was expected to produce, so downstream jobs (link) work
//      unchanged.
//
// Optional environment variables:
//   AST_REUSE_CLANGD       path to the clangd binary (default: the clangd
//                          next to the driver executable)
//   AST_REUSE_COMPILE_DIR  directory holding compile_commands.json
//                          (default: current working directory)
//   AST_REUSE_AST_OUTPUT   where clangd writes the serialized AST
//                          (default: <compile-dir>/<input>.ast)
static bool astReuseListed(StringRef InputFile) {
  const char *List = std::getenv("AST_REUSE_FILES");
  if (!List || !*List)
    return false;
  StringRef InputBase = llvm::sys::path::filename(InputFile);
  SmallVector<StringRef, 8> Entries;
  StringRef(List).split(Entries, ',');
  return llvm::any_of(Entries, [&](StringRef Entry) {
    Entry = Entry.trim();
    return !Entry.empty() && (Entry == InputFile || Entry == InputBase);
  });
}

// Run one external command (Args[0] is the program). Returns its exit code.
static int astReuseExecute(ArrayRef<std::string> Args,
                           ArrayRef<std::optional<StringRef>> Redirects,
                           std::string *ErrMsg, bool *ExecutionFailed) {
  std::vector<const char *> CArgs;
  CArgs.reserve(Args.size() + 1);
  for (const std::string &Arg : Args)
    CArgs.push_back(Arg.c_str());
  CArgs.push_back(nullptr); // toStringRefArray expects a null terminator.
  auto ArgsRef = llvm::toStringRefArray(CArgs.data());
  return llvm::sys::ExecuteAndWait(Args.front(), ArgsRef, std::nullopt,
                                   Redirects, /*SecondsToWait=*/0,
                                   /*MemoryLimit=*/0, ErrMsg, ExecutionFailed);
}

// Serialize the AST of InputFile with clangd, then compile it into
// OutputFile. Returns the exit code of the last command that ran.
static int executeAstReuseJob(const char *DriverExe, StringRef InputFile,
                              StringRef OutputFile,ArrayRef<const char *> OriginalCC1Args,
                              ArrayRef<std::optional<StringRef>> Redirects,
                              std::string *ErrMsg, bool *ExecutionFailed) {
  const char *ClangdEnv = std::getenv("AST_REUSE_CLANGD");
  std::string Clangd;
  if (ClangdEnv && *ClangdEnv)
    Clangd = ClangdEnv;
  else {
    StringRef Parent = llvm::sys::path::parent_path(DriverExe);
    Clangd = Parent.empty() ? "clangd" : (Parent + "/clangd").str();
  }

  const char *CompileDirEnv = std::getenv("AST_REUSE_COMPILE_DIR");
  SmallString<256> CompileDir;
  if (CompileDirEnv && *CompileDirEnv)
    CompileDir = CompileDirEnv;
  else
    llvm::sys::fs::current_path(CompileDir);

  const char *AstOutputEnv = std::getenv("AST_REUSE_AST_OUTPUT");
  SmallString<256> AstOutput;
  if (AstOutputEnv && *AstOutputEnv)
    AstOutput = AstOutputEnv;
  else {
    AstOutput = InputFile;
    AstOutput += ".ast";
  }

  // Step 1: clangd builds the file's AST (with the flags from
  // compile_commands.json) and serializes it.
  std::vector<std::string> ClangdArgs = {
      Clangd,
      "--check=" + InputFile.str(),
      "--compile-commands-dir=" + CompileDir.str().str(),
      "--check-locations=0",
      "--check-no-preamble",
      "--check-ast-output=" + AstOutput.str().str(),
  };
  {
    llvm::errs() << "STClang: ast-reuse [1/2] ";
    for (StringRef Arg : llvm::drop_begin(ClangdArgs))
      llvm::errs() << Arg << ' ';
    llvm::errs() << '\n';
    int R = astReuseExecute(ClangdArgs, Redirects, ErrMsg, ExecutionFailed);
    if (R != 0) {
      llvm::errs() << "STClang: clangd failed to serialize the AST of "
                   << InputFile << '\n';
      return R;
    }
  }

  // // Step 2: compile the serialized AST into the expected .o file.
  // std::vector<std::string> CompileArgs = {
  //     DriverExe, "-c", AstOutput.str().str(), "-o", OutputFile.str()};
  // {
  //   llvm::errs() << "STClang: ast-reuse [2/2] ";
  //   for (StringRef Arg : llvm::drop_begin(CompileArgs))
  //     llvm::errs() << Arg << ' ';
  //   llvm::errs() << '\n';
  //   return astReuseExecute(CompileArgs, Redirects, ErrMsg, ExecutionFailed);
  // }
  // Step 2: replay the original cc1 code-generation command, but use the
  // clangd-serialized AST instead of parsing the source file again.
  std::vector<std::string> CompileArgs;
  CompileArgs.reserve(OriginalCC1Args.size());

  for (const char *Arg : OriginalCC1Args)
    CompileArgs.emplace_back(Arg);

  // Replace the original source input. Search backwards to avoid replacing
  // the value of "-main-file-name" when a relative input path is used.
  bool ReplacedInput = false;
  for (size_t I = CompileArgs.size(); I-- > 1;) {
    if (StringRef(CompileArgs[I]) == InputFile) {
      CompileArgs[I] = AstOutput.str().str();
      ReplacedInput = true;
      break;
    }
  }

  // Tell cc1 that the new input is a serialized AST and retain the expected
  // output filename.
  bool ReplacedLanguage = false;
  bool ReplacedOutput = false;

  for (size_t I = 1; I + 1 < CompileArgs.size(); ++I) {
    if (CompileArgs[I] == "-x") {
      CompileArgs[I + 1] = "ast";
      ReplacedLanguage = true;
      ++I;
      continue;
    }

    if (CompileArgs[I] == "-o") {
      CompileArgs[I + 1] = OutputFile.str();
      ReplacedOutput = true;
      ++I;
    }
  }

  if (!ReplacedInput || !ReplacedLanguage || !ReplacedOutput) {
    if (ErrMsg)
      *ErrMsg = "failed to adapt original cc1 arguments for AST input";

    llvm::errs() << "STClang: cannot adapt original cc1 arguments:"
                 << " input=" << ReplacedInput
                 << " language=" << ReplacedLanguage
                 << " output=" << ReplacedOutput << '\n';
    return 1;
  }

  llvm::errs() << "STClang: ast-reuse [2/2] ";
  for (StringRef Arg : llvm::drop_begin(CompileArgs))
    llvm::errs() << Arg << ' ';
  llvm::errs() << '\n';

  return astReuseExecute(CompileArgs, Redirects, ErrMsg, ExecutionFailed);
}

static int serializeAstReuseJob(
      const char *DriverExe, StringRef InputFile,
      std::string &AstOutputPath,
      ArrayRef<std::optional<StringRef>> Redirects,
      std::string *ErrMsg, bool *ExecutionFailed) {
  const char *ClangdEnv = std::getenv("AST_REUSE_CLANGD");
  std::string Clangd;

  if (ClangdEnv && *ClangdEnv)
    Clangd = ClangdEnv;
  else {
    StringRef Parent = llvm::sys::path::parent_path(DriverExe);
    Clangd = Parent.empty() ? "clangd" : (Parent + "/clangd").str();
  }

  const char *CompileDirEnv = std::getenv("AST_REUSE_COMPILE_DIR");
  SmallString<256> CompileDir;

  if (CompileDirEnv && *CompileDirEnv)
    CompileDir = CompileDirEnv;
  else
    llvm::sys::fs::current_path(CompileDir);

  const char *AstOutputEnv = std::getenv("AST_REUSE_AST_OUTPUT");
  SmallString<256> AstOutput;

  if (AstOutputEnv && *AstOutputEnv)
    AstOutput = AstOutputEnv;
  else {
    AstOutput = InputFile;
    AstOutput += ".ast";
  }

  AstOutputPath = AstOutput.str().str();

  std::vector<std::string> ClangdArgs = {
    Clangd,
    "--check=" + InputFile.str(),
    "--compile-commands-dir=" + CompileDir.str().str(),
    "--check-locations=0",
    "--check-no-preamble",
    "--check-ast-output=" + AstOutputPath,
};

  llvm::errs() << "STClang: ast-reuse [1/2] ";
  for (StringRef Arg : llvm::drop_begin(ClangdArgs))
    llvm::errs() << Arg << ' ';
  llvm::errs() << '\n';

  int R =
      astReuseExecute(ClangdArgs, Redirects, ErrMsg, ExecutionFailed);

  if (R != 0)
    llvm::errs() << "STClang: clangd failed to serialize AST of "
                 << InputFile << '\n';

  return R;
}

// STClang end

int CC1Command::Execute(ArrayRef<std::optional<StringRef>> Redirects,
                        std::string *ErrMsg, bool *ExecutionFailed) const {
  // FIXME: Currently, if there're more than one job, we disable
  // -fintegrate-cc1. If we're no longer a integrated-cc1 job, fallback to
  // out-of-process execution. See discussion in https://reviews.llvm.org/D74447
  if (!InProcess)
    return Command::Execute(Redirects, ErrMsg, ExecutionFailed);

  PrintFileNames();

  SmallVector<const char *, 128> Argv;
  Argv.push_back(getExecutable());
  Argv.append(getArguments().begin(), getArguments().end());
  Argv.push_back(nullptr);
  Argv.pop_back(); // The terminating null element shall not be part of the
                   // slice (main() behavior).

  // This flag simply indicates that the program couldn't start, which isn't
  // applicable here.
  if (ExecutionFailed)
    *ExecutionFailed = false;

  llvm::CrashRecoveryContext CRC;
  CRC.DumpStackAndCleanupOnFailure = true;

  const void *PrettyState = llvm::SavePrettyStackState();
  const Driver &D = getCreator().getToolChain().getDriver();

  // STClang begin
  auto &global = stclang::Global::getInstance();
  global.init(getSource().getKind(), getInputInfos(),
                             getOutputFilenames(), Argv);
  // Skip the normal in-process cc1 run for compile jobs whose input file is
  // listed in AST_REUSE_FILES, and build the .o from a clangd-serialized
  // AST instead.
  // if (global.Mode == stclang::STClang::ON)
  // {
  //   const std::vector<InputInfo> &Inputs = getInputInfos();
  //   const std::vector<std::string> &Outputs = getOutputFilenames();
  //   bool IsCompileJob = Inputs.size() == 1 && Inputs[0].isFilename() &&
  //                       Outputs.size() == 1 &&
  //                       llvm::sys::path::extension(Outputs[0]) == ".o";
  //   if (IsCompileJob && astReuseListed(Inputs[0].getFilename())) {
  //     int AstReuseResult =
  //         executeAstReuseJob(getExecutable(), Inputs[0].getFilename(),
  //                            Outputs[0], Argv, Redirects, ErrMsg,
  //                            ExecutionFailed);
  //
  //     if (AstReuseResult == 0) {
  //       llvm::errs() << "STClang: AST reuse succeeded\n";
  //       return 0;
  //     }
  //
  //     llvm::errs() << "STClang: AST reuse failed with exit code "
  //                  << AstReuseResult
  //                  << "; falling back to normal compilation\n";
  //
  //     // 外部 clangd/clang 启动失败时可能设置这两个值。
  //     // 回退到进程内 CC1 前必须清除。
  //     if (ExecutionFailed)
  //       *ExecutionFailed = false;
  //
  //     if (ErrMsg)
  //       ErrMsg->clear();
  //
  //     // 不 return，也不要修改 Argv，继续向下执行正常 CC1。
  //   }
  // }
  // Method 2: use origin CC1Main when ast is ready
  std::string AstReuseInput;
  if (global.Mode == stclang::STClang::ON) {
    const std::vector<InputInfo> &Inputs = getInputInfos();
    const std::vector<std::string> &Outputs = getOutputFilenames();

    bool IsCompileJob =
        Inputs.size() == 1 && Inputs[0].isFilename() &&
        Outputs.size() == 1 &&
        llvm::sys::path::extension(Outputs[0]) == ".o";

    if (IsCompileJob && astReuseListed(Inputs[0].getFilename())) {
      int SerializeResult = serializeAstReuseJob(
            getExecutable(), Inputs[0].getFilename(), AstReuseInput,
            Redirects, ErrMsg, ExecutionFailed);

      if (SerializeResult == 0) {
        size_t InputIndex = Argv.size();
        size_t LanguageIndex = Argv.size();

        // 只查找索引，暂时不要修改 Argv，避免部分修改后无法回退。
        for (size_t I = Argv.size(); I-- > 1;) {
          if (StringRef(Argv[I]) == Inputs[0].getFilename()) {
            InputIndex = I;
            break;
          }
        }

        for (size_t I = 1; I + 1 < Argv.size(); ++I) {
          if (StringRef(Argv[I]) == "-x") {
            LanguageIndex = I + 1;
            break;
          }
        }

        if (InputIndex != Argv.size() &&
            LanguageIndex != Argv.size()) {
          // 只有全部参数均找到后才修改。
          Argv[InputIndex] = AstReuseInput.c_str();
          Argv[LanguageIndex] = "ast";

          llvm::errs() << "STClang: ast-reuse [2/2] (in-process)";
          for (StringRef Arg : llvm::drop_begin(Argv))
            llvm::errs() << ' ' << Arg;
          llvm::errs() << '\n';
            } else {
              llvm::errs()
                  << "STClang: cannot adapt cc1 arguments; "
                     "falling back to normal source compilation\n";
            }
      } else {
        llvm::errs()
            << "STClang: AST serialization failed; "
               "falling back to normal source compilation\n";

        // clangd 启动失败时可能设置这些值，回退前需要清除。
        if (ExecutionFailed)
          *ExecutionFailed = false;
        if (ErrMsg)
          ErrMsg->clear();
      }
    }
  }
  // STClang end

  // STClang begin
  long long startTsMs = 0;
  long long endTsMs = 0;
  startTsMs = illvm::Time::currentTsMs();
  // STClang end

  int R = 0;
  // Enter ExecuteCC1Tool() instead of starting up a new process
  if (!CRC.RunSafely([&]() { R = D.CC1Main(Argv); })) {
    llvm::RestorePrettyStackState(PrettyState);
    return CRC.RetCode;
  }

  // STClang begin
  endTsMs = illvm::Time::currentTsMs();
  global.NormalTimeMs = endTsMs - startTsMs;
  if (global.runMode == stclang::RunMode::Test)
    global.DumpLogs();
  // STClang end

  return R;
}

void CC1Command::setEnvironment(llvm::ArrayRef<const char *> NewEnvironment) {
  // We don't support set a new environment when calling into ExecuteCC1Tool()
  llvm_unreachable(
      "The CC1Command doesn't support changing the environment vars!");
}

ForceSuccessCommand::ForceSuccessCommand(
    const Action &Source_, const Tool &Creator_,
    ResponseFileSupport ResponseSupport, const char *Executable_,
    const llvm::opt::ArgStringList &Arguments_, ArrayRef<InputInfo> Inputs,
    ArrayRef<InputInfo> Outputs)
    : Command(Source_, Creator_, ResponseSupport, Executable_, Arguments_,
              Inputs, Outputs) {}

void ForceSuccessCommand::Print(raw_ostream &OS, const char *Terminator,
                            bool Quote, CrashReportInfo *CrashInfo) const {
  Command::Print(OS, "", Quote, CrashInfo);
  OS << " || (exit 0)" << Terminator;
}

int ForceSuccessCommand::Execute(ArrayRef<std::optional<StringRef>> Redirects,
                                 std::string *ErrMsg,
                                 bool *ExecutionFailed) const {
  int Status = Command::Execute(Redirects, ErrMsg, ExecutionFailed);
  (void)Status;
  if (ExecutionFailed)
    *ExecutionFailed = false;
  return 0;
}

void JobList::Print(raw_ostream &OS, const char *Terminator, bool Quote,
                    CrashReportInfo *CrashInfo) const {
  for (const auto &Job : *this)
    Job.Print(OS, Terminator, Quote, CrashInfo);
}

void JobList::clear() { Jobs.clear(); }
