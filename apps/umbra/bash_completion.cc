// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the bash completion script is written from the tables. See
// apps/umbra/bash_completion.h for what it completes.
//
// 1. Five functions hold the tables' data. One prints the commands. The
//    other four are each a `case` on the command, which is empty before a
//    command. They give:
//    a. the options of each command;
//    b. the options of each command that take a value;
//    c. how each such value completes;
//    d. how each command's argument completes.
//    Every word in them is single-quoted.
// 2. Three fixed functions add to COMPREPLY the candidates that start with
//    the word: the words of a list, the directories, and the scenes with the
//    directories. The last two have bash show their candidates as file
//    names, with a '/' after a directory.
// 3. The completion function reads the words before the one completed. Then
//    it chooses among those functions. `complete` binds it to the program's
//    name.
//
// The fixed text names its functions after a placeholder, PROGRAM. The
// ReplaceProgram replaces it with the program's name.

#include "bash_completion.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "command_line.h"

namespace umbra::cli {
namespace {

// The placeholder of the program's name in the fixed text below.
constexpr std::string_view kProgramPlaceholder = "PROGRAM";

// The functions that do not depend on the tables, and the completion
// function. kProgramPlaceholder stands for the program's name.
constexpr std::string_view kFixedFunctions =
    R"bash(# Adds the words of the list $1 that start with $2 to COMPREPLY.
_PROGRAM_words() {
  local word
  while IFS='' read -r word; do
    COMPREPLY+=("${word}")
  done < <(compgen -W "$1" -- "$2")
}

# Adds the directories that start with $1 to COMPREPLY.
_PROGRAM_directories() {
  compopt -o filenames 2> /dev/null
  local word
  while IFS='' read -r word; do
    COMPREPLY+=("${word}")
  done < <(compgen -d -- "$1")
}

# Adds the scenes, .usd, .usda, .usdc and .usdz files, and the directories
# that may hold them, that start with $1 to COMPREPLY.
_PROGRAM_scenes() {
  compopt -o filenames 2> /dev/null
  local file
  while IFS='' read -r file; do
    if [[ -d "${file}" || "${file}" == *.usd || "${file}" == *.usd[acz] ]]
    then
      COMPREPLY+=("${file}")
    fi
  done < <(compgen -f -- "$1")
}

# Returns 0 when the option $2 of the command $1 takes a value.
_PROGRAM_takes_value() {
  [[ " $(_PROGRAM_value_options "$1") " == *" $2 "* ]]
}

# Completes the word COMP_CWORD of COMP_WORDS, a command line of PROGRAM,
# into COMPREPLY.
_PROGRAM() {
  COMPREPLY=()
  local cur="${COMP_WORDS[COMP_CWORD]}"
  local command=""
  local option=""
  local ended=""
  local arguments=0
  local word
  local i
  # The words before it, read as the parser reads them: the global
  # options, the command, then its options and arguments. option is the
  # option whose value comes next; bash splits --root=dir into --root, =
  # and dir. ended is set once "--" has ended the command's options, and
  # arguments counts the command's arguments.
  for (( i = 1; i < COMP_CWORD; i++ )); do
    word="${COMP_WORDS[i]}"
    if [[ -n "${option}" ]]; then
      [[ "${word}" == = ]] || option=""
      continue
    fi
    if [[ -z "${ended}" && "${word}" == -?* ]]; then
      if [[ "${word}" == -- ]]; then
        [[ -z "${command}" ]] || ended=1
      elif _PROGRAM_takes_value "${command}" "${word}"; then
        option="${word}"
      fi
    elif [[ -z "${command}" ]]; then
      command="${word}"
    else
      (( ++arguments ))
    fi
  done
  if [[ -n "${option}" ]]; then
    [[ "${cur}" != = ]] || cur=""
    _PROGRAM_value "${command}" "${option}" "${cur}"
    return 0
  fi
  # --root=dir as one word, where COMP_WORDBREAKS has no '='. bash would
  # take --root=renders for a file name, so a directory gets its '/' here.
  if [[ -z "${ended}" && "${cur}" == --*=* ]]; then
    _PROGRAM_value "${command}" "${cur%%=*}" "${cur#*=}"
    compopt +o filenames 2> /dev/null
    for i in "${!COMPREPLY[@]}"; do
      if [[ -d "${COMPREPLY[i]}" ]]; then
        COMPREPLY[i]+=/
        compopt -o nospace 2> /dev/null
      fi
      COMPREPLY[i]="${cur%%=*}=${COMPREPLY[i]}"
    done
    return 0
  fi
  if [[ -z "${ended}" && "${cur}" == -* ]]; then
    _PROGRAM_words "$(_PROGRAM_options "${command}")" "${cur}"
  elif [[ -z "${command}" ]]; then
    _PROGRAM_words "$(_PROGRAM_commands)" "${cur}"
  else
    _PROGRAM_argument "${command}" "${cur}" "${arguments}"
  fi
}

complete -F _PROGRAM PROGRAM
)bash";

// `text` as one single-quoted word of bash, with its own single quotes
// escaped.
std::string Quote(std::string_view text) {
  std::string quoted = "'";
  for (const char character : text) {
    if (character == '\'') {
      quoted += R"('\'')";
    } else {
      quoted += character;
    }
  }
  return quoted + "'";
}

// `words`, separated by spaces, as one single-quoted word.
std::string QuoteWords(std::span<const std::string_view> words) {
  std::string joined;
  for (const std::string_view word : words) {
    if (!joined.empty()) {
      joined += ' ';
    }
    joined += word;
  }
  return Quote(joined);
}

// The names of `option` as the command line writes them: "-q" and
// "--quiet".
std::vector<std::string> OptionNames(const OptionSpec& option) {
  std::vector<std::string> names;
  if (option.short_name != '\0') {
    names.push_back(std::format("-{}", option.short_name));
  }
  names.push_back(std::format("--{}", option.long_name));
  return names;
}

// Which options a list names.
enum class Listed : std::uint8_t {
  // Every option.
  kAll,
  // The options that take a value.
  kValues,
};

// The names of the `options` that `listed` keeps, as one single-quoted
// word.
std::string QuoteOptionNames(std::span<const OptionSpec> options,
                             Listed listed) {
  std::vector<std::string> names;
  for (const OptionSpec& option : options) {
    if (listed == Listed::kAll || option.kind == OptionKind::kValue) {
      std::ranges::move(OptionNames(option), std::back_inserter(names));
    }
  }
  const std::vector<std::string_view> views(names.begin(), names.end());
  return QuoteWords(views);
}

// A bash function `name` after the comment `comment`. Its body is a `case`
// on `subject` ("$1"), with one branch per "patterns) commands" of
// `branches`.
std::string CaseFunction(std::string_view comment, std::string_view name,
                         std::string_view subject,
                         std::span<const std::string> branches) {
  std::string text =
      std::format("# {}\n{}() {{\n  case {} in\n", comment, name, subject);
  for (const std::string& branch : branches) {
    std::format_to(std::back_inserter(text), "    {} ;;\n", branch);
  }
  return text + "  esac\n}\n";
}

// The key of `spec` in the functions' cases: its name. The key is empty for
// the program, whose options come before a command.
std::string_view CaseKey(const CommandSpec& spec, const CommandSpec& program) {
  return &spec == &program ? std::string_view() : spec.name;
}

// The function that prints the options that `listed` keeps of a command.
// Before a command, it prints the program's options.
std::string OptionsFunction(std::string_view prefix,
                            std::span<const CommandSpec* const> specs,
                            const CommandSpec& program, Listed listed) {
  std::vector<std::string> branches;
  for (const CommandSpec* const spec : specs) {
    branches.push_back(std::format("{}) echo {}",
                                   Quote(CaseKey(*spec, program)),
                                   QuoteOptionNames(spec->options, listed)));
  }
  return listed == Listed::kValues
             ? CaseFunction(
                   "Prints the options that take a value of the command $1, "
                   "or the global\n# ones for none.",
                   std::format("{}_value_options", prefix), "\"$1\"", branches)
             : CaseFunction(
                   "Prints the options of the command $1, or the global ones "
                   "for none.",
                   std::format("{}_options", prefix), "\"$1\"", branches);
}

// How the value $3 of `option` completes: to its choices, or to directories
// for a <dir>. Empty for a flag, or for a value of no fixed set that is no
// file.
std::string ValueAction(std::string_view prefix, const OptionSpec& option) {
  if (option.kind != OptionKind::kValue) {
    return {};
  }
  if (!option.choices.empty()) {
    return std::format("{}_words {} \"$3\"", prefix,
                       QuoteWords(option.choices));
  }
  if (option.value_name == "dir") {
    return std::format("{}_directories \"$3\"", prefix);
  }
  return {};
}

// The patterns of `option` of the command `key` in a case on "$1 $2", such
// as 'render --root'. A short name adds one more pattern.
std::string OptionPatterns(std::string_view key, const OptionSpec& option) {
  std::string patterns;
  for (const std::string& name : OptionNames(option)) {
    if (!patterns.empty()) {
      patterns += '|';
    }
    patterns += Quote(std::format("{} {}", key, name));
  }
  return patterns;
}

// The branches of the options of `spec` whose value completes, as
// ValueAction says. `key` is the command's key.
std::vector<std::string> ValueBranches(std::string_view prefix,
                                       const CommandSpec& spec,
                                       std::string_view key) {
  std::vector<std::string> branches;
  for (const OptionSpec& option : spec.options) {
    const std::string action = ValueAction(prefix, option);
    if (!action.empty()) {
      branches.push_back(
          std::format("{}) {}", OptionPatterns(key, option), action));
    }
  }
  return branches;
}

// The function that completes $3, the value of the option $2 of the command
// $1. ValueAction says how.
std::string ValueFunction(std::string_view prefix,
                          std::span<const CommandSpec* const> specs,
                          const CommandSpec& program) {
  std::vector<std::string> branches;
  for (const CommandSpec* const spec : specs) {
    std::ranges::move(ValueBranches(prefix, *spec, CaseKey(*spec, program)),
                      std::back_inserter(branches));
  }
  return CaseFunction(
      "Completes $3, the value of the option $2 of the command $1.",
      std::format("{}_value", prefix), "\"$1 $2\"", branches);
}

// The function that completes $2, an argument of the command $1 after $3
// others. It completes to the argument choices, to the commands for a
// <command>, to the scenes for a <scene>, or to the directories for a
// <dir>. A command whose placeholder has no "..." takes one argument, and
// completes none after it.
std::string ArgumentFunction(std::string_view prefix,
                             std::span<const CommandSpec> commands) {
  std::vector<std::string> branches;
  for (const CommandSpec& command : commands) {
    std::string action;
    if (!command.argument_choices.empty()) {
      action = std::format("{}_words {} \"$2\"", prefix,
                           QuoteWords(command.argument_choices));
    } else if (command.arguments.contains("<command>")) {
      action =
          std::format("{}_words \"$({}_commands)\" \"$2\"", prefix, prefix);
    } else if (command.arguments.contains("<scene>")) {
      action = std::format("{}_scenes \"$2\"", prefix);
    } else if (command.arguments.contains("<dir>")) {
      action = std::format("{}_directories \"$2\"", prefix);
    } else {
      continue;
    }
    const std::string_view single =
        command.arguments.contains("...") ? "" : "(( $3 > 0 )) || ";
    branches.push_back(
        std::format("{}) {}{}", Quote(command.name), single, action));
  }
  return CaseFunction(
      "Completes $2, an argument of the command $1 after $3 "
      "others.",
      std::format("{}_argument", prefix), "\"$1\"", branches);
}

// `text` with every kProgramPlaceholder replaced with `name`.
std::string ReplaceProgram(std::string_view text, std::string_view name) {
  std::string replaced;
  std::size_t start = 0;
  for (std::size_t found = text.find(kProgramPlaceholder);
       found != std::string_view::npos;
       found = text.find(kProgramPlaceholder, start)) {
    replaced += text.substr(start, found - start);
    replaced += name;
    start = found + kProgramPlaceholder.size();
  }
  replaced += text.substr(start);
  return replaced;
}

}  // namespace

std::string FormatBashCompletion(const CommandSpec& program,
                                 std::span<const CommandSpec> commands) {
  const std::string prefix = std::format("_{}", program.name);
  // The program goes first, for its global options, then its commands.
  std::vector<const CommandSpec*> specs = {&program};
  std::vector<std::string_view> names;
  for (const CommandSpec& command : commands) {
    specs.push_back(&command);
    names.push_back(command.name);
  }
  std::string script = std::format(
      "# The completion of {0} for bash, written by `{0} completion bash`.\n"
      "# Enable it with: source <({0} completion bash)\n\n"
      "# Prints the commands.\n"
      "{1}_commands() {{\n  echo {2}\n}}\n\n",
      program.name, prefix, QuoteWords(names));
  script += OptionsFunction(prefix, specs, program, Listed::kAll) + '\n';
  script += OptionsFunction(prefix, specs, program, Listed::kValues) + '\n';
  script += ValueFunction(prefix, specs, program) + '\n';
  script += ArgumentFunction(prefix, commands) + '\n';
  script += ReplaceProgram(kFixedFunctions, program.name);
  return script;
}

}  // namespace umbra::cli
