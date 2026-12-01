// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of umbra's bash completion (apps/umbra/bash_completion.h): the
// script generated from umbra's own tables (apps/umbra/program.h) is valid
// bash, names every command and option, and, run by bash, completes a
// command, an option, an option's value and an argument as a shell would.
//
// bash is driven as it drives a completion: the test sets COMP_WORDS to the
// words of a command line and COMP_CWORD to the index of the last, calls
// _umbra and reads COMPREPLY back, one word a line, from a directory it
// fills with a scene, a file of another kind and a directory. The expected
// words are the ones a user would expect for each command line, written
// out by hand.

#include "bash_completion.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "command_line.h"
#include "program.h"

namespace umbra::umbra {
namespace {

using cli::CommandSpec;
using cli::FlagOption;
using cli::FormatBashCompletion;
using cli::OptionSpec;
using cli::ValueOption;

// The text of the file at `path`, empty when it cannot be read.
std::string ReadFile(const std::filesystem::path& path) {
  const std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return std::move(text).str();
}

// Runs `args`, the first an absolute path, with its stdout into `output`,
// and waits for it. Gives its exit status, or -1 when it cannot start or
// does not exit normally.
int RunProcess(std::vector<std::string> args,
               const std::filesystem::path& output) {
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (std::string& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, output.c_str(),
                                   O_WRONLY | O_CREAT | O_TRUNC, 0644);
  pid_t pid = 0;
  const int spawned =
      posix_spawn(&pid, argv.front(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (spawned != 0) {
    ADD_FAILURE() << "cannot start " << args.front() << ": "
                  << std::generic_category().message(spawned);
    return -1;
  }
  int status = 0;
  if (waitpid(pid, &status, 0) != pid) {
    return -1;
  }
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines it.
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The script of a program's tables, in a directory of its own that holds a
// scene, a file of another kind and a directory, to complete file names
// from.
class BashCompletionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* const test =
        ::testing::UnitTest::GetInstance()->current_test_info();
    directory_ = std::filesystem::path(::testing::TempDir()) /
                 std::format("bash_completion_{}", test->name());
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_ / "work" / "renders");
    std::ofstream(directory_ / "work" / "scene.usda") << "#usda 1.0\n";
    std::ofstream(directory_ / "work" / "notes.txt") << "notes\n";
  }

  void TearDown() override { std::filesystem::remove_all(directory_); }

  // Writes the script of `program` and `commands`, and gives its path.
  std::filesystem::path WriteScript(const CommandSpec& program,
                                    std::span<const CommandSpec> commands) {
    const std::filesystem::path script = directory_ / "completion.bash";
    std::ofstream(script) << FormatBashCompletion(program, commands);
    return script;
  }

  // The words the script completes the last of `words` with, sorted, in
  // the directory work/ with its scene, its other file and its directory.
  std::set<std::string> Complete(const std::filesystem::path& script,
                                 std::string_view function,
                                 const std::vector<std::string>& words) {
    std::vector<std::string> args = {
        "/bin/bash",
        "-c",
        std::format(R"(source "$1" && cd "$2" && shift 2 &&
COMP_WORDS=("$@") && COMP_CWORD=$(( $# - 1 )) && COMPREPLY=() &&
{} && printf '%s\n' "${{COMPREPLY[@]}}")",
                    function),
        "bash",
        script.string(),
        (directory_ / "work").string()};
    args.insert(args.end(), words.begin(), words.end());
    const std::filesystem::path output = directory_ / "completions.txt";
    EXPECT_EQ(RunProcess(std::move(args), output), 0);
    std::set<std::string> completions;
    std::istringstream lines(ReadFile(output));
    for (std::string line; std::getline(lines, line);) {
      if (!line.empty()) {
        completions.insert(line);
      }
    }
    return completions;
  }

  // Completes the last of `words` with umbra's own script.
  std::set<std::string> CompleteUmbra(const std::vector<std::string>& words) {
    return Complete(WriteScript(commands::kProgram, commands::kCommands),
                    "_umbra", words);
  }

  // The test's own directory.
  std::filesystem::path directory_;
};

TEST_F(BashCompletionTest, BashAcceptsTheScriptOfUmbra) {
  const std::filesystem::path script =
      WriteScript(commands::kProgram, commands::kCommands);
  EXPECT_EQ(
      RunProcess({"/bin/bash", "-n", script.string()}, directory_ / "out"), 0);
}

TEST_F(BashCompletionTest, NamesEveryCommandAndOptionOfUmbra) {
  const std::string script =
      FormatBashCompletion(commands::kProgram, commands::kCommands);
  std::vector<CommandSpec> specs = {commands::kProgram};
  specs.insert(specs.end(), commands::kCommands.begin(),
               commands::kCommands.end());
  for (const CommandSpec& spec : specs) {
    if (spec.name != commands::kProgram.name) {
      EXPECT_NE(script.find(spec.name), std::string::npos) << spec.name;
    }
    for (const OptionSpec& option : spec.options) {
      const std::string long_name = std::format("--{}", option.long_name);
      EXPECT_NE(script.find(long_name), std::string::npos)
          << spec.name << " " << long_name;
      if (option.short_name != '\0') {
        const std::string short_name = std::format("-{}", option.short_name);
        EXPECT_NE(script.find(short_name), std::string::npos)
            << spec.name << " " << short_name;
      }
    }
  }
}

TEST_F(BashCompletionTest, CompletesACommand) {
  EXPECT_EQ(CompleteUmbra({"umbra", "re"}), std::set<std::string>{"render"});
  EXPECT_EQ(CompleteUmbra({"umbra", "-q", "w"}),
            std::set<std::string>{"worker"});
}

TEST_F(BashCompletionTest, CompletesTheGlobalOptionsBeforeACommand) {
  EXPECT_EQ(
      CompleteUmbra({"umbra", "-"}),
      (std::set<std::string>{"--version", "-h", "--help", "-q", "--quiet"}));
}

TEST_F(BashCompletionTest, CompletesTheOptionsOfTheCommand) {
  EXPECT_EQ(CompleteUmbra({"umbra", "render", "--chec"}),
            std::set<std::string>{"--checkpoint-interval"});
  EXPECT_EQ(CompleteUmbra({"umbra", "version", "-"}),
            (std::set<std::string>{"--build-options", "-h", "--help"}));
}

TEST_F(BashCompletionTest, CompletesTheShellOfCompletion) {
  EXPECT_EQ(CompleteUmbra({"umbra", "completion", ""}),
            std::set<std::string>{"bash"});
}

TEST_F(BashCompletionTest, CompletesOneArgumentOnly) {
  EXPECT_TRUE(CompleteUmbra({"umbra", "completion", "bash", ""}).empty());
  EXPECT_TRUE(CompleteUmbra({"umbra", "render", "scene.usda", ""}).empty());
}

TEST_F(BashCompletionTest, CompletesACommandForHelp) {
  EXPECT_EQ(CompleteUmbra({"umbra", "help", "en"}),
            std::set<std::string>{"encode"});
}

TEST_F(BashCompletionTest, CompletesScenesForAScene) {
  EXPECT_EQ(CompleteUmbra({"umbra", "render", "--stats", ""}),
            (std::set<std::string>{"renders", "scene.usda"}));
}

TEST_F(BashCompletionTest, CompletesDirectoriesForADirectoryValue) {
  // As bash splits it at '=', and as one word.
  EXPECT_EQ(CompleteUmbra({"umbra", "encode", "--root", "=", ""}),
            std::set<std::string>{"renders"});
  EXPECT_EQ(CompleteUmbra({"umbra", "encode", "--root", ""}),
            std::set<std::string>{"renders"});
  EXPECT_EQ(CompleteUmbra({"umbra", "encode", "--root=r"}),
            std::set<std::string>{"--root=renders/"});
}

TEST_F(BashCompletionTest, CompletesNothingForAValueOfNoFixedSet) {
  EXPECT_TRUE(CompleteUmbra({"umbra", "render", "--frames", ""}).empty());
  // The value is not taken for the scene: the scene follows it.
  EXPECT_EQ(CompleteUmbra({"umbra", "render", "--frames", "1..2", "sc"}),
            std::set<std::string>{"scene.usda"});
}

TEST_F(BashCompletionTest, CompletesTheChoicesOfAnOption) {
  static constexpr std::array<std::string_view, 2> kModes = {"fast", "slow"};
  static constexpr std::array<OptionSpec, 2> kRunOptions = {
      ValueOption('m', "mode", "mode", kModes, "how to run"),
      FlagOption('h', "help", "show this help"),
  };
  static constexpr std::array<CommandSpec, 1> kRun = {{{
      .name = "run",
      .summary = "Run",
      .options = kRunOptions,
      .arguments = {},
      .argument_choices = {},
  }}};
  static constexpr CommandSpec kTool = {
      .name = "tool",
      .summary = "A tool.",
      .options = {},
      .arguments = {},
      .argument_choices = {},
  };
  const std::filesystem::path script = WriteScript(kTool, kRun);
  EXPECT_EQ(Complete(script, "_tool", {"tool", "run", "--mode", "=", "f"}),
            std::set<std::string>{"fast"});
  EXPECT_EQ(Complete(script, "_tool", {"tool", "run", "-m", ""}),
            (std::set<std::string>{"fast", "slow"}));
}

}  // namespace
}  // namespace umbra::umbra
