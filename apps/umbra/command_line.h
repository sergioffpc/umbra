// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The command-line parser of umbra, and its help.
//
// The problem. The system hands a program its command line as a list of texts,
// such as "umbra", "render", "--frames=1..24" and "scene.usda". umbra has to
// know which are options, which value belongs to which option, and which
// command to run. A text that it does not know has to be refused, with a
// message that helps.
//
// The solution. Tables say which commands there are, and which options and
// arguments each takes. Parse reads the texts against the tables, and gives the
// options and arguments found. The help and the shell completion
// (bash_completion.h) come from the same tables.
//
// The shape of a command line. Global options come before the command, and the
// command's own options and arguments after it:
//
//   umbra [<global options>] [<command> [<options>] [<arguments>]]
//
// How options are written. The parser follows the conventions of GNU programs:
//
// - a long option starts with two dashes, and a short one with one: --quiet, or
//   -q;
// - short options without a value may share one dash, and repeat: -qh, -qq;
// - a long option takes its value after '=' or as the next argument:
//   --devices=gpu0, or --devices gpu0;
// - "--" ends the options, so that an argument after it may start with a dash.

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cli {

// What an option takes.
enum class OptionKind : std::uint8_t {
  // Nothing. A flag may repeat, and its count is how often it was given
  // (-qq).
  kFlag,
  // A value, after '=' or as the next argument: --devices=gpu0, or
  // --devices gpu0.
  kValue,
};

// An option of a command, or a global one.
struct OptionSpec {
  // The short name ('q' for -q), or '\0' for none.
  char short_name = '\0';
  // The long name, without dashes ("quiet" for --quiet).
  std::string_view long_name;
  // Whether the option takes a value.
  OptionKind kind = OptionKind::kFlag;
  // For kValue, the placeholder of the value in the help ("when").
  std::string_view value_name;
  // For kValue, the values the option accepts, or empty for any value.
  std::span<const std::string_view> choices;
  // The option's one line of help.
  std::string_view help;
};

// A flag, -<short_name> and --<long_name>. A `short_name` of '\0' means no
// short name.
constexpr OptionSpec FlagOption(char short_name, std::string_view long_name,
                                std::string_view help) {
  return {
      .short_name = short_name,
      .long_name = long_name,
      .kind = OptionKind::kFlag,
      .value_name = {},
      .choices = {},
      .help = help,
  };
}

// An option with a value, --<long_name>=<value_name>. The value must be one
// of `choices`, unless `choices` is empty.
constexpr OptionSpec ValueOption(char short_name, std::string_view long_name,
                                 std::string_view value_name,
                                 std::span<const std::string_view> choices,
                                 std::string_view help) {
  return {
      .short_name = short_name,
      .long_name = long_name,
      .kind = OptionKind::kValue,
      .value_name = value_name,
      .choices = choices,
      .help = help,
  };
}

// A command, or the program itself for its global options.
struct CommandSpec {
  // What the command line calls the command ("render"), or the program's
  // name.
  std::string_view name;
  // The command's one line of help.
  std::string_view summary;
  // The options the command accepts, in the order its help lists them.
  std::span<const OptionSpec> options;
  // The placeholder of the command's arguments in the help ("<scene>"), or
  // empty when it takes none.
  std::string_view arguments;
  // The values that each of the command's arguments accepts ("bash" for
  // <shell>), or empty for any value.
  std::span<const std::string_view> argument_choices;
};

// The options and arguments given to one command. It views the arguments
// passed to Parse, which outlive it.
class UMBRA_POINTER ParsedCommand {
 public:
  // The command's name.
  [[nodiscard]] std::string_view name() const { return name_; }
  // How many times the option with `long_name` was given.
  [[nodiscard]] int Count(std::string_view long_name) const;
  // The last value given to the option with `long_name`, or empty when the
  // option was not given.
  [[nodiscard]] std::string_view Value(std::string_view long_name) const;
  // Every value given to the option with `long_name`, in the order given.
  [[nodiscard]] std::vector<std::string_view> Values(
      std::string_view long_name) const;
  // The arguments that are not options, in order.
  [[nodiscard]] std::span<const std::string_view> arguments() const
      UMBRA_LIFETIMEBOUND {
    return arguments_;
  }

 private:
  friend class Parser;

  // One option given, as the command line gave it.
  struct Occurrence {
    // The option's long name, by which Count and Value find it.
    std::string_view long_name;
    // The option's value, or empty for a flag.
    std::string_view value;
  };

  // See name().
  std::string_view name_;
  // The options given, in the order given, repeats included.
  std::vector<Occurrence> occurrences_;
  // See arguments().
  std::vector<std::string_view> arguments_;
};

// A parsed command line: the global options and, when one was given, the
// command.
struct ParsedCommandLine {
  // The global options, which come before the command. They are named after
  // the program.
  ParsedCommand global;
  // The command, when one was given.
  std::optional<ParsedCommand> command;
};

// Parses `args`, the arguments after the program name, against the
// program's global options and its commands. Fails with kInvalidArgument,
// naming the argument at fault, on:
// - an unknown option or command;
// - a missing or rejected value, or a value given to a flag;
// - an argument where none is expected, or one not among the command's
//   argument choices.
[[nodiscard]] std::expected<ParsedCommandLine, base::core::Error> Parse(
    const CommandSpec& program, std::span<const CommandSpec> commands,
    std::span<const char* const> args UMBRA_LIFETIMEBOUND);

// The error for `name` where a command of `program` is expected, such as
// "'foo' is not an umbra command; see 'umbra --help'".
[[nodiscard]] base::core::Error NotACommand(const CommandSpec& program,
                                            std::string_view name);

// The help of the program: the usage line with the global options, then the
// commands with their summaries.
[[nodiscard]] std::string FormatHelp(const CommandSpec& program,
                                     std::span<const CommandSpec> commands);

// The help of one command, as `<program> <command> -h` shows it. It holds
// the usage line, then the choices of the command's arguments, if any. Then
// it lists the command's options, except -h itself.
[[nodiscard]] std::string FormatCommandHelp(const CommandSpec& program,
                                            const CommandSpec& command);

// Parses the TCP port `text`, the value of `option` (such as "--port"). A
// port is a decimal number from 1 to 65535. Port 0 is refused, since it
// asks the system to choose and names no port. Fails with
// kInvalidArgument, naming `option`, on any other text.
[[nodiscard]] std::expected<base::identity::Port, base::core::Error> ParsePort(
    std::string_view text, std::string_view option);

}  // namespace umbra::cli

UMBRA_ASSUME_NONNULL_END
