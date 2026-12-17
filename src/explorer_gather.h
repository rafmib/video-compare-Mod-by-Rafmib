#pragma once
#include <functional>
#include <string>
#include <vector>

// The --explorer-* commands of the Explorer context menu: gathering of the files of one multi-selection, the left reference, and the
// decision of what a run does (compare, show a message, or just exit). This code is linked into video-compare-shell.exe (the program
// the registry commands start) and into its unit test, never into video-compare.exe: that executable keeps the registry code and
// nothing of the gathering (a named mutex plus spool files plus registry writes in one executable looked like malware to Windows Defender).

// ---- Gathering ----
// The Explorer starts one process per selected file, all within a fraction of a second. Each process writes its path into a file of the
// spool folder, then tries to create a named mutex: the one that created it is the collector, waits until no new file has appeared
// for settle_ms (at most max_wait_ms in total), reads and deletes the files and returns every path; the others return at once.
struct ExplorerGatherConfig {
  std::string spool_folder;  // UTF-8 path of the folder that holds the <pid>-<ticks>-<n>.path files
  std::string mutex_name;    // for example "Local\\VideoCompareMod.ExplorerGather"
  int settle_ms{500};
  int max_wait_ms{5000};
  int stale_seconds{60};     // spool files older than this are deleted on the way
};

// %TEMP%\video-compare-explorer and Local\VideoCompareMod.ExplorerGather with the 500 ms, 5 s and one minute of the plan.
ExplorerGatherConfig default_explorer_gather_config();

struct ExplorerGatherResult {
  bool collector{false};
  std::vector<std::string> paths;  // collector only, in the order the spool folder listed them (not sorted)
  std::string error;               // set when the spool folder cannot be used; the caller then treats the run as a failure
};

ExplorerGatherResult explorer_gather(const ExplorerGatherConfig& config, const std::string& path);

// Natural order: digits compare as numbers, letters without case; the file names are compared first, then the full paths.
bool natural_path_less(const std::string& a, const std::string& b);
void sort_paths_natural(std::vector<std::string>* paths);

// ---- Left reference ----
// left-reference.txt sits next to the settings file; it holds one UTF-8 path.
std::string left_reference_path(const std::string& settings_file_path);
bool write_left_reference(const std::string& settings_file_path, const std::string& video, std::string* error);
bool read_left_reference(const std::string& settings_file_path, std::string* video);  // false when missing or empty

// ---- The --explorer-* options ----
enum class ExplorerCommand { Add, SetLeft, CompareWithLeft, CompareWith };

struct ExplorerInvocation {
  bool found{false};
  ExplorerCommand command{ExplorerCommand::Add};
  std::string file;                          // the argument of the option
  std::vector<std::string> other_arguments;  // every other argument after the program name, in order
  std::string error;                         // option without its file
};

// Looks for one of the four options in args (args[0] is the program name).
ExplorerInvocation parse_explorer_invocation(const std::vector<std::string>& args);

enum class ExplorerOutcomeKind {
  Exit,     // nothing more to do (exit code 0)
  Message,  // show message, then exit
  Compare,  // run a comparison of videos: first is the left video, the others are right videos
};

struct ExplorerOutcome {
  ExplorerOutcomeKind kind{ExplorerOutcomeKind::Exit};
  std::string message;
  bool is_error{false};  // Message: a failure rather than information
  std::vector<std::string> videos;
};

// What the run depends on, injectable for tests.
struct ExplorerEnvironment {
  ExplorerGatherConfig gather;
  std::string settings_file_path;  // the left reference lives next to it
  std::function<std::string(const std::string& right_file)> pick_left_file;  // "Compare with...": the file chosen, "" when cancelled
  std::function<bool(const std::string& path)> file_exists;                  // default: the file system
  std::function<std::vector<std::string>()> pick_videos;                      // start without files: the files chosen, empty when cancelled
  // Used by run_explorer_launcher only.
  std::function<void(const std::string& message, bool is_error)> show_message;  // a message box in the launcher
  // Starts video-compare.exe with these arguments (the other command-line arguments, then the videos, first = left) and does not wait.
  // Returns "" on success, otherwise the text of the error.
  std::function<std::string(const std::vector<std::string>& arguments)> start_compare;
};

constexpr const char* EXPLORER_NEED_TWO_MESSAGE = "Select two or more videos, or use Set as left reference.";
constexpr const char* EXPLORER_NO_REFERENCE_MESSAGE = "Choose a left reference first with Set as left reference.";

ExplorerOutcome run_explorer_command(const ExplorerInvocation& invocation, const ExplorerEnvironment& environment);

// ---- Start without files ----
// video-compare-shell.exe started without an --explorer-* option (the Start menu and desktop shortcuts) asks for the videos in a file
// dialog (several files can be selected), then compares them: natural order, the first on the left, the others on the right.
// pick_videos (in ExplorerEnvironment) returns the files chosen, empty when the dialog was cancelled.

// What the multi-select dialog returns, as the parts of its buffer: one part is the single full path of the file; with several parts
// the first is the folder and the others are file names. Returns the full paths (folder joined with a backslash).
std::vector<std::string> explorer_join_picker_selection(const std::vector<std::string>& parts);

// Cancelled: Exit. One file: pick_left_file asks for the left video (cancelled: Exit). Otherwise Compare with the files in natural order.
ExplorerOutcome run_picker_command(const ExplorerEnvironment& environment);

// True when the path names an existing file (UTF-8).
bool explorer_file_exists(const std::string& path);

// The whole job of video-compare-shell.exe for one --explorer-* command: run_explorer_command, then show the message or start the
// comparison once with every path. Returns the exit code (0, or 1 when a message was an error or the program could not be started).
int run_explorer_launcher(const ExplorerInvocation& invocation, const ExplorerEnvironment& environment);

// The same job for a start without an --explorer-* option: the file dialog, then run_picker_command's outcome. other_arguments are the
// arguments given to the launcher; they are passed to video-compare.exe before the videos.
int run_picker_launcher(const std::vector<std::string>& other_arguments, const ExplorerEnvironment& environment);
