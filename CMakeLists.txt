cmake_minimum_required(VERSION 3.16)
project(fsysview LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(FSYSVIEW_GUI "Build the OpenGL / Dear ImGui viewer" ON)

if(MSVC)
  add_compile_options(/W3 /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# ---------------------------------------------------------------- core library
add_library(fsyscore STATIC
  src/util/lzss.cpp
  src/util/image_io.cpp
  src/formats/fsys.cpp
  src/formats/gxtexture.cpp
  src/formats/hsd.cpp
  src/formats/pkx.cpp
  src/formats/sdr.cpp
  src/formats/datfile.cpp
  src/edit/bone_edit.cpp
  src/edit/bone_edit_hsd.cpp
  src/edit/bone_edit_sdr.cpp
  src/edit/replace_model.cpp
  src/scene/scene.cpp
  src/scene/document.cpp
  src/scene/tev.cpp
  src/export/exporters.cpp
  src/export/brres.cpp
  src/export/collada.cpp
  src/export/fbx.cpp
  src/export/gltf.cpp
  src/export/smd.cpp
  src/export/mmd.cpp
  src/scene/tpose_ref.cpp
  src/scene/tpose_refs_data.cpp
  src/util/xml.cpp
  src/util/json.cpp
  src/import/import.cpp
  src/import/smd_import.cpp
  src/import/dae_import.cpp
  src/import/fbx_import.cpp
  src/import/gltf_import.cpp
  src/import/pmx_import.cpp
)
target_include_directories(fsyscore PUBLIC src ${TP}/stb)

# ------------------------------------------------------------------ executable
set(APP_SOURCES src/app/main.cpp src/app/cli.cpp)

if(FSYSVIEW_GUI)
  find_package(OpenGL REQUIRED)
  find_package(glfw3 3.3 QUIET)
  if(NOT glfw3_FOUND AND WIN32 AND EXISTS ${TP}/glfw/src/win32_init.c)
    # bundled GLFW 3.4 (Windows backend), also used by fsysview.sln
    file(GLOB GLFW_SRC ${TP}/glfw/src/*.c)
    add_library(glfw STATIC ${GLFW_SRC})
    target_include_directories(glfw PUBLIC ${TP}/glfw/include)
    target_compile_definitions(glfw PRIVATE _GLFW_WIN32 UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(glfw PUBLIC gdi32 user32 shell32)
  elseif(NOT glfw3_FOUND)
    include(FetchContent)
    set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git GIT_TAG 3.4)
    FetchContent_MakeAvailable(glfw)
  endif()
  add_library(imgui STATIC
    ${TP}/imgui/imgui.cpp ${TP}/imgui/imgui_draw.cpp ${TP}/imgui/imgui_tables.cpp
    ${TP}/imgui/imgui_widgets.cpp ${TP}/imgui/imgui_demo.cpp
    ${TP}/imgui/backends/imgui_impl_glfw.cpp ${TP}/imgui/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui PUBLIC ${TP}/imgui ${TP}/imgui/backends)
  target_link_libraries(imgui PUBLIC glfw)
  add_library(glad STATIC ${TP}/glad/src/gl.c)
  target_include_directories(glad PUBLIC ${TP}/glad/include)

  list(APPEND APP_SOURCES src/render/renderer.cpp src/app/gui.cpp src/app/native_dialog.cpp)
endif()

add_executable(fsysview ${APP_SOURCES})
target_link_libraries(fsysview PRIVATE fsyscore)
if(FSYSVIEW_GUI)
  target_compile_definitions(fsysview PRIVATE FSYSVIEW_GUI=1)
  target_link_libraries(fsysview PRIVATE imgui glad glfw OpenGL::GL ${CMAKE_DL_LIBS})
  if(WIN32)
    target_link_libraries(fsysview PRIVATE ole32 shell32 uuid)  # native file dialog
  endif()
endif()
