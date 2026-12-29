// Test M: query-only observations of ORIGINAL XR draw state.
// Test G proved that a late alpha-only pass reaches the XR compositor.
// Tests J/L proved late ARM/snapshot depth cannot discriminate geometry.
// This module identifies original scene draw programs and blend/depth state
// before deciding whether a precise alpha correction is safe.
// No GL state changes, no FBO attachment changes, no shader replacement.
#include <GLES3/gl32.h>
#include <android/log.h>
#include <array>
#include <string>
#include <string_view>
#include <unordered_set>

namespace {
#define MLOG(...) ((void)0)
struct State {
    unsigned generation=0;
    std::unordered_set<GLuint> fingerprinted;
    unsigned fingerprints=0;
};
thread_local State r;
void Fingerprint(GLuint program) {
    if(!program || r.fingerprints>=48 ||
       !r.fingerprinted.insert(program).second)return;
    ++r.fingerprints;
    GLint active=0;glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&active);
    std::string names;
    const GLint inspect=active<2048?active:2048;
    for(GLint i=0;i<inspect;++i){
        std::array<GLchar,160> buf{};
        GLsizei len=0;GLint arraySize=0;GLenum type=0;
        glGetActiveUniform(program,static_cast<GLuint>(i),
            static_cast<GLsizei>(buf.size()),&len,&arraySize,&type,buf.data());
        if(len<=0)continue;
        std::string_view n(buf.data(),static_cast<size_t>(len));
        if(n.starts_with("Xhlslcc_") || n.starts_with("hlslcc_") ||
           n.starts_with("unity_") || n.starts_with("_Light") ||
           n.starts_with("_SH"))continue;
        if(names.size()+n.size()+2>1100)break;
        if(!names.empty())names+=",";
        names.append(n.data(),n.size());
    }
    MLOG("GT_AA_ORIG_PROGRAM gen=%u prog=%u activeUniforms=%d "
         "fingerprint=[%s] identityNotYetProven=1",
         r.generation,program,active,names.c_str());
}
}
namespace GraphicsTweaks::Passthrough::BloomOffOriginalDrawAudit {
void Observe(unsigned generation,unsigned serial,unsigned draw,
             unsigned path,GLsizei count,GLint fbo) {
    // Rate-limit by XR render pass; do not query thousands of draws/frame.
    if(draw==0 || draw>96 || fbo<=0)return;
    if(r.generation!=generation){
        r={};r.generation=generation;
    }
    GLint program=0,srcRGB=0,dstRGB=0,srcA=0,dstA=0;
    GLint eqRGB=0,eqA=0,depthFunc=0,stencilFunc=0;
    GLboolean writeMask[4]={},depthWrite=GL_FALSE;
    glGetIntegerv(GL_CURRENT_PROGRAM,&program);
    glGetBooleanv(GL_COLOR_WRITEMASK,writeMask);
    glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
    glGetIntegerv(GL_DEPTH_FUNC,&depthFunc);
    glGetIntegerv(GL_BLEND_SRC_RGB,&srcRGB);
    glGetIntegerv(GL_BLEND_DST_RGB,&dstRGB);
    glGetIntegerv(GL_BLEND_SRC_ALPHA,&srcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA,&dstA);
    glGetIntegerv(GL_BLEND_EQUATION_RGB,&eqRGB);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA,&eqA);
    glGetIntegerv(GL_STENCIL_FUNC,&stencilFunc);
    MLOG("GT_AA_ORIG_DRAW gen=%u pass=%u draw=%u path=%u count=%d "
         "fbo=%d prog=%d blend=%d srcRGB=%d dstRGB=%d srcA=%d dstA=%d "
         "eqRGB=%d eqA=%d depthTest=%d depthWrite=%d depthFunc=%d "
         "stencilTest=%d stencilFunc=%d colorMask=%d%d%d%d "
         "alphaToCoverage=%d sampleCoverage=%d sampleMask=%d",
         generation,serial,draw,path,count,fbo,program,
         glIsEnabled(GL_BLEND)==GL_TRUE?1:0,
         srcRGB,dstRGB,srcA,dstA,eqRGB,eqA,
         glIsEnabled(GL_DEPTH_TEST)==GL_TRUE?1:0,
         depthWrite==GL_TRUE?1:0,depthFunc,
         glIsEnabled(GL_STENCIL_TEST)==GL_TRUE?1:0,stencilFunc,
         writeMask[0]?1:0,writeMask[1]?1:0,
         writeMask[2]?1:0,writeMask[3]?1:0,
         glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE)==GL_TRUE?1:0,
         glIsEnabled(GL_SAMPLE_COVERAGE)==GL_TRUE?1:0,
         glIsEnabled(GL_SAMPLE_MASK)==GL_TRUE?1:0);
    Fingerprint(static_cast<GLuint>(program));
}
}