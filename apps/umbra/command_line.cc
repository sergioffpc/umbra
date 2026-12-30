// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra's command line is parsed, and how its help is laid out.
// command_line.h says what the parser accepts.
//
// 1. A Parser for the program's global options takes options until the first
//    argument that is not one. That argument names the command.
// 2. A second Parser, for that command, takes the rest. Options and arguments
//    come in any order. After "--", everything is an argument.
// 3. The Parser looks up each option:
//    a. A long option goes by its name: --name or --name=value.
//    b. A group of short options (-qh) goes one letter at a time. An option in
//       it that takes a value takes the rest of the group, or the next
//       argument.
//    c. A value must be among the option's choices, when it has any. An
//       argument must be among the command's argument choices, when it has any.
// 4. The help starts with the usage line, made from the tables. The line wraps
//    at 80 columns, under its first token. Then come the choices of the
//    arguments, if any, and each option. The text of an option starts at column
//    28, or on the next line when the option's names are too wide.

#include "command_line.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"

namespace umbra::cli {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

int ParsedCommand::Count(std::string_view long_name) const {
  return static_cast<int>(
      std::ranges::count(occurrences_, long_name, &Occurrence::long_name));
}

std::string_view ParsedCommand::Value(std::string_view long_name) const {
  const auto last = std::ranges::find(occurrences_ | std::views::reverse,
                                      long_name, &Occurrence::long_name);
  return last == std::ranges::rend(occurrences_) ? std::string_view()
                                                 : last->value;
}

std::vector<std::string_view> ParsedCommand::Values(
    std::string_view long_name) const {
  std::vector<std::string_view> values;
  for (const Occurrence& occurrence : occurrences_) {
    if (occurrence.long_name == long_name) {
      values.push_back(occurrence.value);
    }
  }
  return values;
}

// Parses the arguments of one command at a time. It is a class so that
// ParsedCommand can grant it access to its fields.
class Parser {
 public:
  // `command` names the command in messages. It is empty for the global
  // options.
  Parser(const CommandSpec& spec, std::vector<std::string_view> args,
         std::string_view command)
      : spec_(&spec), args_(std::move(args)), command_(command) {
    parsed_.name_ = spec.name;
  }

  // Parses options and arguments until the end. When `commands` is not
  // empty, it stops at the first argument instead. That argument names a
  // command, and is left for the command's own parser. Returns how many
  // arguments it consumed.
  std::expected<std::size_t, Error> Run(std::span<const CommandSpec> commands);

  // What the parser parsed, valid while the arguments passed to Parse are.
  // The caller moves it out once Run has succeeded.
  [[nodiscard]] ParsedCommand& parsed() { return parsed_; }

 private:
  // Whether `arg`, at the current position, is an option (or "--").
  [[nodiscard]] bool IsOption(std::string_view arg) const;
  // Consumes `arg`, the argument at the current position, as an option or as
  // an argument of the command.
  std::expected<void, Error> Step(std::string_view arg);
  // Consumes the option `arg`, already stepped past. "--" ends the options,
  // "--..." is a long option, and "-..." is a run of short ones.
  std::expected<void, Error> ParseOption(std::string_view arg);
  // Adds `arg` as an argument of the command, and steps past it. Fails when
  // the command takes no argument, or `arg` is not among its choices.
  std::expected<void, Error> AddArgument(std::string_view arg);
  // Consumes a long option, `arg` without its "--": "name" or "name=value".
  // Fails on an unknown name, or a value given to a flag.
  std::expected<void, Error> ParseLong(std::string_view arg);
  // Consumes a run of short options, `arg` without its "-". Each letter is a
  // flag, until a value option takes the rest of the run as its value.
  std::expected<void, Error> ParseShorts(std::string_view arg);
  // The option whose short name is `name`. Fails when there is none.
  [[nodiscard]] std::expected<const OptionSpec*, Error> FindShort(
      char name) const;
  // Adds a kValue option, with its value from TakeValue.
  std::expected<void, Error> AddValue(
      const OptionSpec& option, std::optional<std::string_view> inline_value);
  // The value of a kValue option. It is `inline_value` when it was given
  // after '=' or in the same short argument. Otherwise it is the next
  // argument.
  std::expected<std::string_view, Error> TakeValue(
      const OptionSpec& option, std::optional<std::string_view> inline_value);
  // Records one occurrence of `option`, with `value` (empty for a flag).
  // Fails when the value is not among the option's choices.
  std::expected<void, Error> Add(const OptionSpec& option,
                                 std::string_view value);
  // A kInvalidArgument error of `message`, prefixed by the command's name
  // when it parses a command.
  [[nodiscard]] Error Fail(std::string message) const;

  // Whether "--" has ended the options.
  enum class Options : std::uint8_t {
    // Arguments starting with '-' are options.
    kOpen,
    // "--" was given: every later argument is a plain argument.
    kEnded,
  };

  // The command that the parser parses, or the program for the global
  // options. It outlives the parser.
  const CommandSpec* spec_;
  // The arguments left to the parser. For the global options, they follow
  // the program's name. For a command, they follow the command's name.
  std::vector<std::string_view> args_;
  // See the constructor.
  std::string_view command_;
  // The index in args_ of the argument to consume next.
  std::size_t next_ = 0;
  // Whether options are still recognized.
  Options options_ = Options::kOpen;
  // What the parser has parsed so far.
  ParsedCommand parsed_;
};

namespace {

// How messages write an option: --long, or -s when it has no long name.
std::string OptionName(const OptionSpec& option) {
  return option.long_name.empty() ? std::format("-{}", option.short_name)
                                  : std::format("--{}", option.long_name);
}

// Joins choices as "a, b or c".
std::string JoinChoices(std::span<const std::string_view> choices) {
  std::string joined;
  std::size_t left = choices.size();
  for (const std::string_view choice : choices) {
    joined += choice;
    --left;
    if (left > 0) {
      joined += left == 1 ? " or " : ", ";
    }
  }
  return joined;
}

}  // namespace

Error Parser::Fail(std::string message) const {
  if (!command_.empty()) {
    message = std::format("{}: {}", command_, message);
  }
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

std::expected<std::size_t, Error> Parser::Run(
    std::span<const CommandSpec> commands) {
  while (next_ < args_.size()) {
    const std::string_view arg = args_.at(next_);
    if (!IsOption(arg) && !commands.empty()) {
      return next_;
    }
    if (auto step = Step(arg); !step.has_value()) {
      return std::unexpected(std::move(step.error()));
    }
  }
  return next_;
}

std::expected<void, Error> Parser::Step(std::string_view arg) {
  if (!IsOption(arg)) {
    return AddArgument(arg);
  }
  ++next_;
  return ParseOption(arg);
}

bool Parser::IsOption(std::string_view arg) const {
  return options_ == Options::kOpen && arg.starts_with('-') && arg != "-";
}

std::expected<void, Error> Parser::ParseOption(std::string_view arg) {
  if (arg == "--") {
    options_ = Options::kEnded;
    return {};
  }
  return arg.starts_with("--") ? ParseLong(arg.substr(2))
                               : ParseShorts(arg.substr(1));
}

std::expected<void, Error> Parser::AddArgument(std::string_view arg) {
  if (spec_->arguments.empty()) {
    return std::unexpected(Fail(std::format("unexpected argument '{}'", arg)));
  }
  if (!spec_->argument_choices.empty() &&
      !std::ranges::contains(spec_->argument_choices, arg)) {
    return std::unexpected(
        Fail(std::format("{} expects {}, got '{}'", spec_->arguments,
                         JoinChoices(spec_->argument_choices), arg)));
  }
  parsed_.arguments_.push_back(arg);
  ++next_;
  return {};
}

std::expected<void, Error> Parser::ParseLong(std::string_view arg) {
  const std::size_t equals = arg.find('=');
  const std::string_view name = arg.substr(0, equals);
  const auto option =
      std::ranges::find(spec_->options, name, &OptionSpec::long_name);
  if (name.empty() || option == spec_->options.end()) {
    return std::unexpected(Fail(std::format("unknown option '--{}'", name)));
  }
  const std::optional<std::string_view> inline_value =
      equals == std::string_view::npos
          ? std::nullopt
          : std::optional<std::string_view>(arg.substr(equals + 1));
  if (option->kind == OptionKind::kFlag) {
    if (inline_value.has_value()) {
      return std::unexpected(
          Fail(std::format("option '--{}' takes no value", name)));
    }
    return Add(*option, {});
  }
  return AddValue(*option, inline_value);
}

std::expected<void, Error> Parser::ParseShorts(std::string_view arg) {
  while (!arg.empty()) {
    const char name = arg.front();
    arg.remove_prefix(1);
    auto option = FindShort(name);
    if (!option.has_value()) {
      return std::unexpected(std::move(option.error()));
    }
    if ((*option)->kind == OptionKind::kValue) {
      // The rest of the argument, if any, is the value (-ofile).
      return AddValue(**option,
                      arg.empty() ? std::nullopt : std::optional(arg));
    }
    if (auto added = Add(**option, {}); !added.has_value()) {
      return added;
    }
  }
  return {};
}

std::expected<const OptionSpec*, Error> Parser::FindShort(char name) const {
  const auto option =
      std::ranges::find(spec_->options, name, &OptionSpec::short_name);
  if (name == '\0' || option == spec_->options.end()) {
    return std::unexpected(Fail(std::format("unknown option '-{}'", name)));
  }
  return &*option;
}

std::expected<void, Error> Parser::AddValue(
    const OptionSpec& option, std::optional<std::string_view> inline_value) {
  return TakeValue(option, inline_value).and_then([&](std::string_view value) {
    return Add(option, value);
  });
}

std::expected<std::string_view, Error> Parser::TakeValue(
    const OptionSpec& option, std::optional<std::string_view> inline_value) {
  if (inline_value.has_value()) {
    return *inline_value;
  }
  if (next_ == args_.size()) {
    return std::unexpected(
        Fail(std::format("option '{}' expects a value", OptionName(option))));
  }
  return args_.at(next_++);
}

std::expected<void, Error> Parser::Add(const OptionSpec& option,
                                       std::string_view value) {
  if (option.kind == OptionKind::kValue && !option.choices.empty() &&
      !std::ranges::contains(option.choices, value)) {
    return std::unexpected(
        Fail(std::format("option '{}' expects {}, got '{}'", OptionName(option),
                         JoinChoices(option.choices), value)));
  }
  parsed_.occurrences_.push_back(
      {.long_name = option.long_name, .value = value});
  return {};
}

Error NotACommand(const CommandSpec& program, std::string_view name) {
  return {ErrorCode::kInvalidArgument,
          std::format("'{}' is not an {} command; see '{} --help'", name,
                      program.name, program.name)};
}

std::expected<ParsedCommandLine, Error> Parse(
    const CommandSpec& program, std::span<const CommandSpec> commands,
    std::span<const char* const> args) {
  const std::vector<std::string_view> views(args.begin(), args.end());
  Parser global(program, views, {});
  auto consumed = global.Run(commands);
  if (!consumed.has_value()) {
    return std::unexpected(std::move(consumed.error()));
  }
  ParsedCommandLine line{
      .global = std::move(global.parsed()),
      .command = std::nullopt,
  };
  // Every argument was a global option: there is no command.
  if (*consumed == views.size()) {
    return line;
  }
  const std::string_view name = views.at(*consumed);
  const auto command = std::ranges::find(commands, name, &CommandSpec::name);
  if (command == commands.end()) {
    return std::unexpected(NotACommand(program, name));
  }
  Parser parser(
      *command,
      {std::next(views.begin(), static_cast<std::ptrdiff_t>(*consumed + 1)),
       views.end()},
      name);
  if (auto ran = parser.Run({}); !ran.has_value()) {
    return std::unexpected(std::move(ran.error()));
  }
  line.command = std::move(parser.parsed());
  return line;
}

namespace {

// The width of a usage line before it wraps.
constexpr std::size_t kUsageWidth = 80;
// The widest that an option's names may be for its help to follow on the
// same line. Wider names put the help on the next line.
constexpr std::size_t kOptionsWidth = 26;
// The fewest spaces between an option's names and its help.
constexpr std::size_t kOptionsGap = 2;
// The indent of an option's line in a command's help.
constexpr std::string_view kOptionsIndent = "    ";

// Whether `option` is -h, --help. Every command takes it, and a command's
// help leaves it out.
bool IsHelp(const OptionSpec& option) { return option.long_name == "help"; }

// An option in a usage line: "[-q | --quiet]", "[--devices=<list>]".
std::string UsageToken(const OptionSpec& option) {
  const std::string long_form =
      option.kind == OptionKind::kValue
          ? std::format("--{}=<{}>", option.long_name, option.value_name)
          : std::format("--{}", option.long_name);
  if (option.short_name == '\0') {
    return std::format("[{}]", long_form);
  }
  const std::string short_form =
      option.kind == OptionKind::kValue
          ? std::format("-{} <{}>", option.short_name, option.value_name)
          : std::format("-{}", option.short_name);
  return std::format("[{} | {}]", short_form, long_form);
}

// "usage: <prefix> <tokens>", wrapped under the first token.
std::string UsageLines(std::string_view prefix,
                       std::span<const std::string> tokens) {
  std::string text = std::format("usage: {}", prefix);
  const std::size_t indent = text.size() + 1;
  std::size_t column = text.size();
  for (const std::string& token : tokens) {
    if (column > indent && column + 1 + token.size() > kUsageWidth) {
      text += '\n' + std::string(indent, ' ') + token;
      column = indent + token.size();
    } else {
      text += ' ' + token;
      column += 1 + token.size();
    }
  }
  return text + '\n';
}

// The usage tokens of a command's options and arguments. The help option
// named `help_name`, if any, is left out.
std::vector<std::string> OptionTokens(const CommandSpec& spec,
                                      std::string_view help_name) {
  std::vector<std::string> tokens;
  for (const OptionSpec& option : spec.options) {
    if (option.long_name != help_name) {
      tokens.push_back(UsageToken(option));
    }
  }
  if (!spec.arguments.empty()) {
    tokens.emplace_back(spec.arguments);
  }
  return tokens;
}

// One option's line in a command's help:
// "    --devices=<list>      render on these devices".
std::string OptionHelpLine(const OptionSpec& option) {
  std::string names(kOptionsIndent);
  if (option.short_name != '\0') {
    std::format_to(std::back_inserter(names), "-{}, ", option.short_name);
  }
  std::format_to(std::back_inserter(names), "--{}", option.long_name);
  if (option.kind == OptionKind::kValue) {
    std::format_to(std::back_inserter(names), "=<{}>", option.value_name);
  }
  if (names.size() <= kOptionsWidth) {
    return std::format("{:<{}}{}\n", names, kOptionsWidth + kOptionsGap,
                       option.help);
  }
  return std::format("{}\n{:<{}}{}\n", names, "", kOptionsWidth + kOptionsGap,
                     option.help);
}

// The line of a command's arguments in its help, when they have choices,
// such as "    <shell>                   bash".
std::string ArgumentHelpLine(const CommandSpec& command) {
  return std::format("{}{:<{}}{}\n", kOptionsIndent, command.arguments,
                     kOptionsWidth + kOptionsGap - kOptionsIndent.size(),
                     JoinChoices(command.argument_choices));
}

}  // namespace

std::string FormatHelp(const CommandSpec& program,
                       std::span<const CommandSpec> commands) {
  std::string help = UsageLines(program.name, OptionTokens(program, {}));
  const std::size_t indent =
      std::string_view("usage: ").size() + program.name.size() + 1;
  // "<command> [<args>]" on its own line, under the first global option.
  std::format_to(std::back_inserter(help), "{:<{}}<command> [<args>]\n\n", "",
                 indent);
  std::format_to(std::back_inserter(help), "These are the {} commands:\n",
                 program.name);
  const std::size_t width = std::ranges::max(
      commands | std::views::transform([](const CommandSpec& command) {
        return command.name.size();
      }));
  for (const CommandSpec& command : commands) {
    std::format_to(std::back_inserter(help), "   {:<{}}   {}\n", command.name,
                   width, command.summary);
  }
  std::format_to(std::back_inserter(help),
                 "\nSee '{} help <command>' to read about a specific "
                 "command.\n",
                 program.name);
  return help;
}

std::string FormatCommandHelp(const CommandSpec& program,
                              const CommandSpec& command) {
  std::string help =
      UsageLines(std::format("{} {}", program.name, command.name),
                 OptionTokens(command, "help"));
  if (std::ranges::all_of(command.options, IsHelp) &&
      command.argument_choices.empty()) {
    return help;
  }
  help += '\n';
  if (!command.argument_choices.empty()) {
    help += ArgumentHelpLine(command);
  }
  for (const OptionSpec& option : command.options) {
    if (!IsHelp(option)) {
      help += OptionHelpLine(option);
    }
  }
  return help;
}

std::expected<base::identity::Port, Error> ParsePort(std::string_view text,
                                                     std::string_view option) {
  // Reads into a wider integer, so the range check catches a number above
  // 65535 rather than wrapping it. The whole text must be the number.
  std::uint32_t port = 0;
  const char* const first = std::to_address(text.begin());
  const char* const last = std::to_address(text.end());
  const auto [end, error] = std::from_chars(first, last, port);
  if (error != std::errc() || end != last || port == 0 || port > 65535) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("invalid port '{}' for {}: a number from 1 to 65535",
                          text, option)));
  }
  return base::identity::Port{static_cast<std::uint16_t>(port)};
}

}  // namespace umbra::cli
