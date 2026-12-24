/*!
 * @file main.cpp
 * Main for the game. Launches the runtime.
 */

#define STBI_WINDOWS_UTF8

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

#include "runtime.h"

#include "common/global_profiler/GlobalProfiler.h"
#include "common/log/log.h"
#include "common/util/FileUtil.h"
#include "common/util/dialogs.h"
#include "common/util/os.h"
#include "common/util/term_util.h"
#include "common/util/unicode_util.h"
#include "common/versions/versions.h"

#include "game/common/game_common_types.h"
#include "game/graphics/enhanced_state.h"
#include "graphics/gfx_test.h"

#include "third-party/CLI11.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifdef _WIN32
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

/*!
 * Set up logging system to log to file.
 * @param verbose : should we print debug-level messages to stdout?
 */
void setup_logging(const std::string& game_name, bool verbose, bool disable_ansi_colors) {
  // (Enhanced: a parallel test instance logs to its own file, e.g. jak3_i2.<time>.log)
  const int instance = enhanced_instance_number();
  lg::set_file(instance ? fmt::format("{}_i{}", game_name, instance) : game_name);
  if (verbose) {
    lg::set_file_level(lg::level::debug);
    lg::set_stdout_level(lg::level::debug);
    lg::set_flush_level(lg::level::debug);
  } else {
    // (Enhanced: info, not debug: lg::debug is ~500 "link and exec" lines per boot, display modes
    // skipped and DVD seeks; -v brings them back)
    lg::set_file_level(lg::level::info);
    lg::set_stdout_level(lg::level::info);
    lg::set_flush_level(lg::level::warn);
  }
  if (disable_ansi_colors) {
    lg::disable_ansi_colors();
  }
  lg::initialize();
  lg::install_crash_flush();
}

std::string game_arg_documentation() {
  // clang-format off
  std::string output = fmt::format(fmt::emphasis::bold, "Game Args (passed through to the game runtime after '--')\n");
  output += fmt::format(fmt::fg(fmt::color::gray), "Order matters, some args will negate others (see kmachine.cpp for details)\n");
  output += fmt::format(fmt::fg(fmt::color::gray), "Args with `*` are not well supported\n\n");
  // Common args
  output += fmt::format(fmt::emphasis::bold, "Common:\n");
  output += "  -cd          * Use the DVD drive for everything. This is how the game runs in retail\n";
  output += "  -cddata      * Use the DVD drive for everything but IOP modules\n";
  output += "  -deviso      * One of two modes for testing without the need for DVDs\n";
  output += "  -fakeiso       The other of two modes for testing without the need for DVDs\n";
  output += "  -boot          Used to set GOAL up for running the game in retail mode\n";
  output += "  -debug         Used to set GOAL up for debugging/development\n";
  output += "  -debug-mem     Used to set up GOAL in debug mode, but not to load debug-segments\n";
  output += "  -nokernel      An added mode to allow booting without a KERNEL.CGO for testing\n";
  output += "  -nosound       An added mode to allow booting without sound for testing\n";
  output += "  -level [name]  Used to inform the game to boot a specific level the default level is `#f`\n";
  // Jak 1 Related
  output += fmt::format(fmt::emphasis::bold | fmt::fg(fmt::color::orange), "Jak 1:\n");
  output += "  -demo          Boot the game in demo mode\n";
  // Jak 2 only
  output += fmt::format(fmt::emphasis::bold | fmt::fg(fmt::color::purple), "Jak 2:\n");
  output += "  -demo          Boot the game in demo mode\n";
  output += "  -kiosk         Boot the game in kiosk demo mode\n";
  output += "  -preview       Boot the game in preview demo mode\n";
  output += "  -debug-boot    Used to boot the game in retail mode, but with debug segments\n";
  output += "  -user [name]   Specify the debugging username, the default is `unknown`\n";
  output += "  -art [name]    Specify the art-group name to set `DebugBootArtGroup`, there is no default\n";
  // clang-format on
  return output;
}

/*!
 * Trilogy: the next game starts in a process of its own. It used to boot in this one, with everything
 * the old game had left in statics: names of its graphics context (Jak II -> Jak 3 crashed on them)
 * and lists read once, for one game. Its command line is this one's: the environment names the game.
 */
constexpr const char* kSwitchGameEnv = "JAK_TRILOGY_GAME";        // the game to boot, over --game
constexpr const char* kSwitchRestoreEnv = "JAK_TRILOGY_RESTORE";  // 1: from its newest save

void set_env(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value);  // ("" removes it)
#else
  if (*value) {
    setenv(name, value, 1);
  } else {
    unsetenv(name);
  }
#endif
}

#ifdef _WIN32
// The first process stays, waiting: the launcher (and Steam) wait for it to end. A game it started
// that is left for another one ends with one of these codes + the game, so there are never more
// than two processes.
constexpr const char* kSwitchChildEnv = "JAK_TRILOGY_CHILD";
constexpr DWORD kSwitchExitCode = 0x4A414B00;

// boots the game named in the environment and waits for it; false: it couldn't start
bool run_child(DWORD& exit_code) {
  wchar_t exe[MAX_PATH];
  const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) {
    return false;
  }
  std::wstring cmd = GetCommandLineW();
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si,
                      &pi)) {
    return false;
  }
  // (closing this process closes the game too; its window may come to the front, as this one's did)
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
  limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (job) {
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
    AssignProcessToJobObject(job, pi.hProcess);
  }
  AllowSetForegroundWindow(pi.dwProcessId);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  // (what the old game still holds here goes out of memory)
  SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
  WaitForSingleObject(pi.hProcess, INFINITE);
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hProcess);
  if (job) {
    CloseHandle(job);
  }
  return true;
}
#endif

// Returns only if no new process could start (nothing: the game boots in this one, as before), or on
// Windows with the exit code when the games started from here are done
std::optional<int> switch_process(GameVersion game, bool restore, [[maybe_unused]] char** argv) {
  // (the test switch: "25,40" = after 25 s, and the next game after 40 s)
  if (const char* at = std::getenv("JAK_TRILOGY_SWITCH_AT")) {
    const std::string all = at;
    const auto comma = all.find(',');
    set_env("JAK_TRILOGY_SWITCH_AT", comma == std::string::npos ? "" : all.substr(comma + 1).c_str());
  }
  set_env(kSwitchGameEnv, version_to_game_name(game).c_str());
  set_env(kSwitchRestoreEnv, restore ? "1" : "");
#ifdef _WIN32
  if (std::getenv(kSwitchChildEnv)) {
    lg::finish();
    std::fflush(nullptr);
    std::_Exit((int)(kSwitchExitCode + (DWORD)game + (restore ? 16 : 0)));
  }
  set_env(kSwitchChildEnv, "1");
  while (true) {
    DWORD code = 0;
    if (!run_child(code)) {
      lg::error("[enhanced] no process for the next game (error {}): it boots in this one", GetLastError());
      break;
    }
    const DWORD next = code - kSwitchExitCode;
    if ((next & ~16u) < 1 || (next & ~16u) > 3) {
      return (int)code;
    }
    set_env(kSwitchGameEnv, version_to_game_name((GameVersion)(next & ~16u)).c_str());
    set_env(kSwitchRestoreEnv, (next & 16) ? "1" : "");
  }
  set_env(kSwitchChildEnv, "");
#else
  // (the same process number: what started the game keeps following it)
  std::fflush(nullptr);
  execv(file_util::get_current_executable_path().c_str(), argv);
  lg::error("[enhanced] no process for the next game (error {}): it boots in this one", errno);
#endif
  set_env(kSwitchGameEnv, "");
  set_env(kSwitchRestoreEnv, "");
  return {};
}

/*!
 * Entry point for the game.
 */
int main(int argc, char** argv) {
  char** const os_argv = argv;
  ArgumentGuard u8_guard(argc, argv);

  // CLI flags
  bool show_version = false;
  std::string game_name = "jak1";
  bool verbose_logging = false;
  bool disable_avx2 = false;
  bool disable_display = false;
  bool enable_profiling = false;
  bool enable_portable = false;
  bool disable_save_location_override = false;
  std::string profile_until_event = "";
  std::string gpu_test = "";
  std::string gpu_test_out_path = "";
  int port_number = -1;
  fs::path project_path_override;
  fs::path user_config_dir_override;
  std::vector<std::string> game_args;
  CLI::App app{"OpenGOAL Game Runtime"};
  app.add_flag("--version", show_version, "Display the built revision");
  app.add_option("-g,--game", game_name, "The game name: 'jak1' or 'jak2'");
  app.add_flag("-v,--verbose", verbose_logging, "Enable verbose logging on stdout");
  app.add_flag(
      "--port", port_number,
      "Specify port number for listener connection (default is 8112 for Jak 1 and 8113 for Jak 2)");
  app.add_flag("--no-avx2", disable_avx2, "Disable AVX2 for testing");
  app.add_flag("--no-display", disable_display, "Disable video display");
  app.add_flag("--profile", enable_profiling, "Enables profiling immediately from startup");
  app.add_flag("--portable", enable_portable,
               "Save settings and saves relative to the game's executable, takes precedence over "
               "--config-path");
  app.add_flag("--disable_save_location_override", disable_save_location_override,
               "If --config-path is provided along with this flag, saves will still be loaded and "
               "stored to the default location");
  app.add_option("--profile-until-event", profile_until_event,
                 "Stops recording profile events once an event with this name is seen");
  app.add_option("--gpu-test", gpu_test,
                 "Tests for minimum graphics requirements.  Valid Options are: [opengl]");
  app.add_option("--gpu-test-out-path", gpu_test_out_path,
                 "Where to store the gpu test result file");
  app.add_option("--proj-path", project_path_override,
                 "Specify the location of the 'data/' folder");
  app.add_option("--config-path", user_config_dir_override,
                 "Override the location where all user configuration and saves are saved");
  app.footer(game_arg_documentation());
  app.add_option("Game Args", game_args,
                 "Remaining arguments (after '--') that are passed-through to the game itself");
  define_common_cli_arguments(app);
  app.allow_extras();
  CLI11_PARSE(app, argc, argv);

  // Trilogy: started by a game switch (switch_process): straight into that game
  if (const char* next = std::getenv(kSwitchGameEnv); next && *next) {
    game_name = next;
    const char* restore = std::getenv(kSwitchRestoreEnv);
    g_enhanced_switch_restore = restore && *restore == '1';
    g_enhanced_menu.start_menu_shown = true;
    set_env(kSwitchGameEnv, "");
    set_env(kSwitchRestoreEnv, "");
  }

  // Log the version the game is compiled against so we don't have to guess
  lg::info("Compiled Version: {}", build_revision());

  // Override the user's config dir, potentially (either because it was explicitly provided
  // or because it's portable mode)
  if (enable_portable) {
    lg::info("Portable mod enabled");
    user_config_dir_override = fs::path(file_util::get_current_executable_path()).parent_path();
  }
  if (!user_config_dir_override.empty()) {
    lg::info("Overriding config directory with: {}", user_config_dir_override.string());
    file_util::override_user_config_dir(user_config_dir_override, !disable_save_location_override);
  }

  if (show_version) {
    lg::print("{}", build_revision());
    return 0;
  }

  if (!gpu_test.empty() && !gpu_test_out_path.empty()) {
    const auto output = tests::run_gpu_test(gpu_test);
    json data = output;
    try {
      file_util::write_text_file(gpu_test_out_path, data.dump(2));
    } catch (std::exception& e) {
      return 1;
    }
    return 0;
  }

  prof().set_enable(enable_profiling);
  prof().set_waiting_for_event(profile_until_event);

  // Create struct with all non-kmachine handled args to pass to the runtime
  GameLaunchOptions game_options;
  game_options.disable_display = disable_display;
  game_options.game_version = game_name_to_version(game_name);
  game_options.server_port =
      port_number == -1 ? DECI2_PORT - 1 + (int)game_options.game_version : port_number;

  // Figure out if the CPU has AVX2 to enable higher performance AVX2 versions of functions.
  setup_cpu_info();
  // If the CPU doesn't have AVX, GOAL code won't work and we exit.
  if (!get_cpu_info().has_avx) {
// Check if we are on a modern enough version of macOS so that AVX can be
// emulated via rosetta
#ifdef __APPLE__
    auto macos_major_version = get_macos_major_version();
    if (macos_major_version < 15.0) {
      lg::info(
          "Your CPU does not support AVX. But the newer version of Rosetta supports it, update to "
          "atleast Sequoia to run OpenGOAL!");
      dialogs::create_error_message_dialog(
          "Unmet Requirements",
          "Your CPU does not support AVX. But the newer version of Rosetta supports it, update to "
          "atleast Sequoia to run OpenGOAL!");
      return -1;
    }
#else
    lg::info("Your CPU does not support AVX, which is required for OpenGOAL.");
    dialogs::create_error_message_dialog(
        "Unmet Requirements", "Your CPU does not support AVX, which is required for OpenGOAL.");
    return -1;
#endif
  }

  // set up file paths for resources. This is the full repository when developing, and the data
  // directory (a subset of the full repo) in release versions
  if (project_path_override.empty()) {
    lg::info("No project path provided, looking for data/ folder in current directory");
    if (!file_util::setup_project_path({})) {
      return 1;
    }
  } else if (!file_util::setup_project_path(project_path_override)) {
    return 1;
  }

  if (disable_avx2) {
    // for debugging the non-avx2 code paths, there's a flag to manually disable.
    lg::info("Note: AVX2 code has been manually disabled.");
    get_cpu_info().has_avx2 = false;
  }

#ifndef __AVX2__
  if (get_cpu_info().has_avx2) {
    // printf("Note: your CPU supports AVX2, but this build was not compiled with AVX2 support\n");
    get_cpu_info().has_avx2 = false;
  }
#endif

  if (get_cpu_info().has_avx2) {
    lg::info("AVX2 mode enabled");
  } else {
    lg::info("AVX2 mode disabled");
  }

  try {
    setup_logging(game_name, verbose_logging, _cli_flag_disable_ansi);
  } catch (const std::exception& e) {
    lg::error("Failed to setup logging: {}", e.what());
    return 1;
  }

  if (enhanced_instance_number()) {
    lg::info("Enhanced instance {}: listener port {}", enhanced_instance_number(),
             DECI2_PORT - 1 + (int)game_options.game_version + enhanced_port_offset());
  }

  bool force_debug_next_time = false;
  bool force_retail_next_time = false;
  // always start with an empty arg, as internally kmachine starts at `1` not `0`
  std::vector<const char*> arg_ptrs = {""};
  g_enhanced_debug_toolbar =
      std::find(game_args.begin(), game_args.end(), "-debug") != game_args.end();
  for (auto& str : game_args) {
    arg_ptrs.push_back(str.data());
  }

  while (true) {
    if (force_debug_next_time) {
      // I'd like to check and not add duplicates, unfortunately since the game
      // cares about ordering...that's likely error prone if the user passed args in the wrong order
      // ie. -debug -boot (we'd skip adding things, but the order would be wrong).
      game_args.push_back("-boot");
      game_args.push_back("-debug");
      force_debug_next_time = false;
      arg_ptrs = {""};  // see above for rationale
      for (auto& str : game_args) {
        arg_ptrs.push_back(str.data());
      }
    }
    if (force_retail_next_time) {
      force_retail_next_time = false;
      arg_ptrs = {""};  // see above for rationale
      for (auto& str : game_args) {
        if (str != "-debug") {
          arg_ptrs.push_back(str.data());
        }
      }
    }

    // run the runtime in a loop so we can reset the game and have it restart cleanly
    lg::info("OpenGOAL Runtime {}.{}", versions::GOAL_VERSION_MAJOR, versions::GOAL_VERSION_MINOR);
    try {
      MasterExit = RuntimeExitStatus::RUNNING;
      auto exit_status = exec_runtime(game_options, arg_ptrs.size(), arg_ptrs.data());
      switch (exit_status) {
        case RuntimeExitStatus::EXIT:
          return 0;
        case RuntimeExitStatus::RESTART_RUNTIME:
        case RuntimeExitStatus::RUNNING:
          break;
        case RuntimeExitStatus::RESTART_IN_DEBUG:
          force_debug_next_time = true;
          break;
        case RuntimeExitStatus::RESTART_IN_RETAIL:
          force_retail_next_time = true;
          break;
        case RuntimeExitStatus::SWITCH_GAME:
          // Trilogy: the next game, with the same arguments, in a new process (or else in this one)
          lg::info("Switching to {}", version_to_game_name(g_switch_game_to));
          if (const auto code = switch_process(g_switch_game_to, g_enhanced_switch_restore, os_argv)) {
            return *code;
          }
          game_options.game_version = g_switch_game_to;
          if (port_number == -1) {
            game_options.server_port = DECI2_PORT - 1 + (int)game_options.game_version;
          }
          break;
      }
    } catch (std::exception& ex) {
      lg::error("Unexpected exception occurred - {}", ex.what());
      throw ex;
    }
  }
  return 0;
}
