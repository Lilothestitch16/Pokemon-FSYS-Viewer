#include <cstdio>
#include <string>
#include <vector>

#include "app.h"

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
#ifdef FSYSVIEW_GUI
    if (args.empty()) return fv::runGui("");
    if (args[0] == "gui") return fv::runGui(args.size() > 1 ? args[1] : "");
    // Double-clicking / dragging a file onto the executable opens the GUI.
    if (args.size() == 1 && args[0].size() > 0 && args[0][0] != '-' && args[0].find('.') != std::string::npos)
        return fv::runGui(args[0]);
#else
    if (args.empty()) args.push_back("help");
#endif
    return fv::runCli(args);
}
