// Native file dialogs: the Windows Explorer dialog (IFileOpenDialog /
// IFileSaveDialog, with file-type filters and a folder picker), or zenity /
// kdialog on Linux. The GUI falls back to its own dialog when none is available.
#pragma once
#include <string>
#include <vector>

namespace fv {

struct FileFilter {
    std::string name;                  // "FSYS archives"
    std::vector<std::string> patterns; // "*.fsys"
};

enum class DialogKind { Open, Save, Folder };

enum class DialogResult { Chosen, Cancelled, Unavailable };

// owner: the HWND of the parent window on Windows (nullptr otherwise).
// startDir / defaultName may be empty. defaultExt ("fsys", no dot) is appended
// to a typed save name without one.
DialogResult nativeFileDialog(void* owner, DialogKind kind, const std::string& title, const std::string& startDir,
                              const std::string& defaultName, const std::vector<FileFilter>& filters,
                              const std::string& defaultExt, std::string& out);

}  // namespace fv
