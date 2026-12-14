#include "app/native_dialog.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#else
#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
#endif

#include <filesystem>

namespace fv {

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

template <class T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() { return p; }
};

}  // namespace

DialogResult nativeFileDialog(void* owner, DialogKind kind, const std::string& title, const std::string& startDir,
                              const std::string& defaultName, const std::vector<FileFilter>& filters,
                              const std::string& defaultExt, std::string& out) {
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool uninit = SUCCEEDED(init);
    DialogResult result = DialogResult::Unavailable;
    {
        ComPtr<IFileDialog> dlg;
        HRESULT hr = kind == DialogKind::Save
                         ? CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))
                         : CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
        if (SUCCEEDED(hr)) {
            DWORD opts = 0;
            dlg->GetOptions(&opts);
            opts |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
            if (kind == DialogKind::Folder) opts |= FOS_PICKFOLDERS;
            if (kind == DialogKind::Open) opts |= FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
            if (kind == DialogKind::Save) opts |= FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST;
            dlg->SetOptions(opts);
            if (!title.empty()) dlg->SetTitle(widen(title).c_str());

            // file types: names shown as "FSYS archives (*.fsys)"
            std::vector<std::wstring> names, specs;
            for (const FileFilter& f : filters) {
                std::string spec, shown;
                for (const std::string& p : f.patterns) {
                    spec += (spec.empty() ? "" : ";") + p;
                    shown += (shown.empty() ? "" : ", ") + p;
                }
                names.push_back(widen(f.name + " (" + shown + ")"));
                specs.push_back(widen(spec));
            }
            std::vector<COMDLG_FILTERSPEC> fs;
            for (size_t i = 0; i < names.size(); ++i) fs.push_back({names[i].c_str(), specs[i].c_str()});
            if (kind != DialogKind::Folder && !fs.empty()) {
                dlg->SetFileTypes(UINT(fs.size()), fs.data());
                dlg->SetFileTypeIndex(1);
            }
            if (!defaultExt.empty()) dlg->SetDefaultExtension(widen(defaultExt).c_str());
            if (!startDir.empty()) {
                std::error_code ec;
                std::filesystem::path dirp = std::filesystem::absolute(std::filesystem::u8path(startDir), ec);
                ComPtr<IShellItem> folder;
                if (!ec && SUCCEEDED(SHCreateItemFromParsingName(dirp.wstring().c_str(), nullptr, IID_PPV_ARGS(&folder))))
                    dlg->SetFolder(folder.p);
            }
            if (!defaultName.empty()) dlg->SetFileName(widen(defaultName).c_str());

            hr = dlg->Show(static_cast<HWND>(owner));
            if (SUCCEEDED(hr)) {
                ComPtr<IShellItem> item;
                if (SUCCEEDED(dlg->GetResult(&item))) {
                    PWSTR path = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                        out = narrow(path);
                        CoTaskMemFree(path);
                        result = DialogResult::Chosen;
                    }
                }
            } else {
                result = DialogResult::Cancelled;  // HRESULT_FROM_WIN32(ERROR_CANCELLED) or a failure shown to the user
            }
        }
    }
    if (uninit) CoUninitialize();
    return result;
}

#else  // zenity / kdialog

namespace {

std::string quote(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}
bool have(const char* tool) {
    std::string cmd = std::string("command -v ") + tool + " >/dev/null 2>&1";
    return std::system(cmd.c_str()) == 0;
}
// runs a command; returns its exit status and first output line
int run(const std::string& cmd, std::string& line) {
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return -1;
    char buf[4096];
    line.clear();
    while (std::fgets(buf, sizeof buf, p)) line += buf;
    int st = pclose(p);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

}  // namespace

DialogResult nativeFileDialog(void*, DialogKind kind, const std::string& title, const std::string& startDir,
                              const std::string& defaultName, const std::vector<FileFilter>& filters,
                              const std::string& defaultExt, std::string& out) {
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) return DialogResult::Unavailable;
    std::string start = startDir.empty() ? std::string(".") : startDir;
    std::string startPath = defaultName.empty() ? start + "/" : start + "/" + defaultName;
    std::string cmd;
    if (have("zenity")) {
        cmd = "zenity --file-selection --title=" + quote(title) + " --filename=" + quote(startPath);
        if (kind == DialogKind::Save) cmd += " --save --confirm-overwrite";
        if (kind == DialogKind::Folder) cmd += " --directory";
        if (kind != DialogKind::Folder)
            for (const FileFilter& f : filters) {
                std::string pats;
                for (auto& p : f.patterns) pats += (pats.empty() ? "" : " ") + (p == "*.*" ? std::string("*") : p);
                cmd += " --file-filter=" + quote(f.name + " | " + pats);
            }
    } else if (have("kdialog")) {
        std::string filt;
        for (const FileFilter& f : filters) {
            std::string pats;
            for (auto& p : f.patterns) pats += (pats.empty() ? "" : " ") + (p == "*.*" ? std::string("*") : p);
            filt += (filt.empty() ? "" : "\n") + f.name + " (" + pats + ")";
        }
        if (kind == DialogKind::Folder) cmd = "kdialog --getexistingdirectory " + quote(start);
        else cmd = std::string("kdialog ") + (kind == DialogKind::Save ? "--getsavefilename " : "--getopenfilename ") + quote(startPath) +
                   " " + quote(filt);
        cmd += " --title " + quote(title);
    } else {
        return DialogResult::Unavailable;
    }
    cmd += " 2>/dev/null";
    std::string line;
    int st = run(cmd, line);
    if (st != 0 || line.empty()) return DialogResult::Cancelled;
    out = line;
    if (kind == DialogKind::Save && !defaultExt.empty() && std::filesystem::path(out).extension().empty()) out += "." + defaultExt;
    return DialogResult::Chosen;
}

#endif

}  // namespace fv
