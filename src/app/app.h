#pragma once
#include <string>
#include <vector>

namespace fv {

int runCli(const std::vector<std::string>& args);
#ifdef FSYSVIEW_GUI
int runGui(const std::string& initialFile);
struct RenderOptions {
    int entry = -1;
    int anim = -1;
    float frame = 0;
    int width = 1024, height = 1024;
    float yaw = 30.f, pitch = 15.f;
    bool shiny = false;
    bool skeleton = false;
    bool wireframe = false;
    bool tpose = false;
};
int renderOffscreen(const std::string& file, const std::string& outPng, const RenderOptions& opt);
#endif

}  // namespace fv
