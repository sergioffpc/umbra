// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Renders a reference scene with the built umbra executable.
// reference_scene.h explains what a reference scene is.
//
// How a scene is rendered:
//
// 1. Start UMBRA_EXECUTABLE as `umbra render --devices=cpu0 --root=<root>
//    <scene>.usda`. Its stdout and stderr go into <root>/umbra.log. It runs
//    with the environment of this process, which CTest sets up as umbra
//    requires.
// 2. Wait for it to end. On a failure, return its log.
// 3. Find the one OpenEXR file under the run directories of <root>. That
//    file is the scene's one render product.

#include "reference_scene.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace umbra::references {
namespace {

// Returns what umbra writes on stdout and stderr, read from `log`. It
// returns an empty string when `log` cannot be read.
std::string LogOf(const std::filesystem::path& log) {
  std::ifstream file(log);
  std::stringstream contents;
  contents << file.rdbuf();
  return contents.str();
}

// Runs umbra with `arguments`, its stdout and stderr into `log`. It returns
// umbra's exit status, or 128 plus the signal that ends umbra. It returns -1
// when umbra cannot start, or when the wait for it fails.
int RunUmbra(std::vector<std::string> arguments,
             const std::filesystem::path& log) {
  std::string program = UMBRA_EXECUTABLE;
  std::vector<char*> argv{program.data()};
  for (std::string& argument : arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log.c_str(),
                                   O_WRONLY | O_CREAT | O_TRUNC, 0644);
  posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
  pid_t pid = -1;
  const int spawned =
      posix_spawn(&pid, argv.front(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (spawned != 0) {
    return -1;
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return -1;
    }
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

}  // namespace

std::filesystem::path ScenesDirectory() { return UMBRA_REFERENCES_DIR; }

std::filesystem::path ReferenceOf(const std::string& name) {
  return ScenesDirectory() / (name + ".exr");
}

std::vector<std::string> SceneNames() {
  std::vector<std::string> names;
  std::error_code error;
  for (const auto& entry :
       std::filesystem::directory_iterator(ScenesDirectory(), error)) {
    if (entry.path().extension() == ".usda") {
      names.push_back(entry.path().stem().string());
    }
  }
  std::ranges::sort(names);
  return names;
}

std::expected<std::filesystem::path, std::string> RenderScene(
    const std::string& name, const std::filesystem::path& root) {
  std::error_code error;
  std::filesystem::create_directories(root, error);
  if (error) {
    return std::unexpected(
        std::format("cannot create {}: {}", root.string(), error.message()));
  }
  const std::filesystem::path log = root / "umbra.log";
  const int status = RunUmbra(
      {"render", "--devices=cpu0", std::format("--root={}", root.string()),
       (ScenesDirectory() / (name + ".usda")).string()},
      log);
  if (status != 0) {
    return std::unexpected(std::format("umbra render of {} exited {}:\n{}",
                                       name, status, LogOf(log)));
  }
  std::vector<std::filesystem::path> written;
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(root, error)) {
    if (entry.path().extension() == ".exr") {
      written.push_back(entry.path());
    }
  }
  if (written.size() != 1) {
    return std::unexpected(std::format(
        "umbra render of {} wrote {} OpenEXR files under {}, not one", name,
        written.size(), root.string()));
  }
  return written.front();
}

}  // namespace umbra::references
