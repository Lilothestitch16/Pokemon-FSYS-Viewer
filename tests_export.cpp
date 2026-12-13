#include <cstdio>
#include <cmath>
#include <string>
#include <cstring>
#include "scene/scene.h"
#include "export/mdl0.h"
#include "scene/tev.h"
#include "export/chr0.h"
#include "util/binary.h"
#include "app.h"
#include <vector>
using namespace fv;
int run();
int main(int argc, char** argv){ if(argc>1) return runCli(std::vector<std::string>(argv+1, argv+argc)); return run(); }
int run(){
  std::printf("start\n"); std::fflush(stdout);
  Model m; m.name="cube";
  std::printf("model ok\n"); std::fflush(stdout);
  Bone b; b.name="root"; b.parent=-1; m.bones.push_back(b);
  Bone b2; b2.name="tip"; b2.parent=0; b2.trans={1,0,0}; m.bones.push_back(b2);
  m.bones[0].children.push_back(1);
  Mesh me; me.name="body"; me.ownerBone=0; me.material=0; me.uvCount=1;
  float v[8][3]={{-1,-1,-1},{1,-1,-1},{1,1,-1},{-1,1,-1},{-1,-1,1},{1,-1,1},{1,1,1},{-1,1,1}};
  int f[12][3]={{0,2,1},{0,3,2},{4,5,6},{4,6,7},{0,1,5},{0,5,4},{1,2,6},{1,6,5},{2,3,7},{2,7,6},{3,0,4},{3,4,7}};
  for(auto&p:v){ Vertex vt; vt.pos={p[0],p[1],p[2]}; vt.nrm={0,0,1}; vt.uv[0]={0,0}; me.verts.push_back(vt); }
  for(auto&t:f){ me.indices.push_back(t[0]); me.indices.push_back(t[1]); me.indices.push_back(t[2]); }
  m.meshes.push_back(me);
  Material mat; mat.name="mat0"; mat.diffuse={1,1,1,1}; m.materials.push_back(mat);
  Image im; im.name="tex0"; im.width=4; im.height=4; im.rgba.assign(64,200); im.format=6; m.images.push_back(im);
  Animation a; a.name="wave"; a.frameCount=10;
  BoneTrack bt; bt.bone=1;
  Curve cx; cx.channel=CH_ROTX; cx.keys={{0,0,0,0},{10,0,1.0f,0}}; bt.curves.push_back(cx);
  Curve ty; ty.channel=CH_TRAY; ty.keys={{0,0,0,0},{10,0,0.5f,0}}; bt.curves.push_back(ty);
  a.bones.push_back(bt); m.anims.push_back(a);
  std::printf("scene built\n"); std::fflush(stdout);
  std::string why;
  if(!canExportMdl0(m,why)){printf("cannot: %s\n",why.c_str());return 1;}
  Mdl0Options o; o.name="cube";
  std::printf("writing mdl0\n"); std::fflush(stdout);
  std::printf("name=[%s] meshes=%zu bones=%zu mats=%zu imgs=%zu\n", o.name.c_str(), m.meshes.size(), m.bones.size(), m.materials.size(), m.images.size()); std::fflush(stdout);
  { fv::tev::Program pg = fv::tev::build(m, &m.materials[0]); std::printf("tev stages=%zu order=%zu\n", pg.stages.size(), pg.order.size()); std::fflush(stdout);
    std::printf("calling buildShader\n"); std::fflush(stdout); }
  Bytes mdl;
  {
    mdl = writeMdl0(m, o);
    std::printf("mdl0 written %zu\n", mdl.size()); std::fflush(stdout);
  }
  Bytes br=writeMdl0Brres(m,o);
  Chr0Options co; co.name="wave";
  std::printf("writing chr0\n"); std::fflush(stdout);
  Bytes chr=writeChr0(m,m.anims[0],co);
  std::printf("chr0 done\n"); std::fflush(stdout);
  Bytes br2=writeChr0Brres(m,co);
  std::printf("mdl0 size=%zu\n", mdl.size()); std::fflush(stdout);
  writeFile("testdata/cube.mdl0",mdl);
  std::printf("wrote mdl0\n"); std::fflush(stdout);
  writeFile("testdata/cube.brres",br);
  writeFile("testdata/wave.chr0",chr);
  writeFile("testdata/anims.brres",br2);
  printf("mdl0 %zu  brres %zu  chr0 %zu  anims.brres %zu\n",mdl.size(),br.size(),chr.size(),br2.size());
  printf("mdl0 magic %.4s ver %u size %u\n",(char*)&mdl[0], rd32(mdl,8), rd32(mdl,4));
  printf("chr0 magic %.4s ver %u frames %u entries %u\n",(char*)&chr[0], rd32(chr,8), rd16(chr,0x1C), rd16(chr,0x1E));
  printf("brres magic %.4s size %u\n",(char*)&br[0], rd32(br,4));
  return 0;
}
