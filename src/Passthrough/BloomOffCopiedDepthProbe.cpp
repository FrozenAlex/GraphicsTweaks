// GT #17 Test L: read the D24S8 copy from Test K and sparse original color at the
// proven late XR framebuffer boundary. The target framebuffer is NEVER
// rebound, and all color, depth, and stencil writes remain disabled.
// GPU readback is deferred with a fence, avoiding blocking the game.
#include <GLES3/gl32.h>
#include <android/log.h>
#include <array>
#include <cstring>
#include <string>

namespace {
#define LLOG(...) ((void)0)
constexpr GLuint kSlot=7;
constexpr GLuint kBins=16;
constexpr unsigned kCadence=256, kLimit=12;
constexpr const char* kVS=R"GLSL(#version 320 es
#extension GL_OVR_multiview2 : require
layout(num_views=2) in;
flat out int vEye;
void main() {
    vEye=int(gl_ViewID_OVR);
    vec2 p=gl_VertexID==0?vec2(-1.0,-1.0):
           gl_VertexID==1?vec2(3.0,-1.0):vec2(-1.0,3.0);
    gl_Position=vec4(p,0.0,1.0);
}
)GLSL";
constexpr const char* kFS=R"GLSL(#version 320 es
#extension GL_EXT_shader_framebuffer_fetch : require
precision highp float;
precision highp sampler2DArray;
flat in int vEye;
uniform sampler2DArray uDepthCopy;
layout(location=0) inout highp vec4 oldColor;
layout(std430,binding=7) buffer Stats { uint bins[16]; };
void main() {
    // At 2016x2112: ~1100 sampled pixels per eye, not millions.
    ivec2 p=ivec2(gl_FragCoord.xy);
    if((p.x&63)!=0 || (p.y&63)!=0)return;
    highp float d=texelFetch(uDepthCopy,ivec3(p,vEye),0).r;
    highp float a=oldColor.a;
    highp float rgb=max(oldColor.r,max(oldColor.g,oldColor.b));
    bool valid=(d==d && d>=0.0 && d<=1.0);
    bool nearDepth=valid && d<=0.000001;
    bool interior=valid && d>0.000001 && d<0.999999;
    bool farDepth=valid && d>=0.999999;
    bool missing=a<0.015, bright=rgb>0.05;
    atomicAdd(bins[0],1u);
    if(nearDepth)atomicAdd(bins[1],1u);
    if(interior)atomicAdd(bins[2],1u);
    if(farDepth)atomicAdd(bins[3],1u);
    if(!valid)atomicAdd(bins[4],1u);
    if(missing)atomicAdd(bins[5],1u);
    if(a>=0.015 && a<0.95)atomicAdd(bins[6],1u);
    if(a>=0.95)atomicAdd(bins[7],1u);
    if(bright && missing)atomicAdd(bins[8],1u);
    if(bright && interior)atomicAdd(bins[9],1u);
    if(bright && farDepth)atomicAdd(bins[10],1u);
    if(bright && nearDepth)atomicAdd(bins[11],1u);
    if(missing && interior)atomicAdd(bins[12],1u);
    if(bright && missing && farDepth)atomicAdd(bins[13],1u);
    if(bright && missing && nearDepth)atomicAdd(bins[14],1u);
    if(bright && missing && interior)atomicAdd(bins[15],1u);
}
)GLSL";
struct Hist {
    GLuint program=0,buffer=0;
    GLint sampler=-1;
    GLsync pending=nullptr;
    unsigned calls=0,samples=0,reports=0;
    bool failed=false;
};
thread_local Hist r;
GLuint Compile(GLenum kind,const char* code) {
    GLuint id=glCreateShader(kind);
    if(!id)return 0;
    glShaderSource(id,1,&code,nullptr);glCompileShader(id);
    GLint ok=0;glGetShaderiv(id,GL_COMPILE_STATUS,&ok);
    if(ok)return id;
    GLint n=0;glGetShaderiv(id,GL_INFO_LOG_LENGTH,&n);
    std::string message(static_cast<size_t>(n>0?n:1),'\0');
    if(n>0)glGetShaderInfoLog(id,n,nullptr,message.data());
    LLOG("GT_OFF_TEST_L COMPILE_FAILED kind=0x%x text=%s",kind,message.c_str());
    glDeleteShader(id);return 0;
}
bool Ensure() {
    if(r.program && r.buffer && glIsProgram(r.program)==GL_TRUE &&
       glIsBuffer(r.buffer)==GL_TRUE)return true;
    if(r.failed)return false;
    GLint maxSlots=0;
    glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS,&maxSlots);
    if(maxSlots<=static_cast<GLint>(kSlot)){
        LLOG("GT_OFF_TEST_L SKIP maxSSBOBindings=%d",maxSlots);
        r.failed=true;return false;
    }
    GLuint vs=Compile(GL_VERTEX_SHADER,kVS),fs=Compile(GL_FRAGMENT_SHADER,kFS);
    if(!vs||!fs){
        if(vs)glDeleteShader(vs);if(fs)glDeleteShader(fs);
        r.failed=true;return false;
    }
    GLuint program=glCreateProgram();
    glAttachShader(program,vs);glAttachShader(program,fs);
    glLinkProgram(program);
    glDeleteShader(vs);glDeleteShader(fs);
    GLint ok=0;glGetProgramiv(program,GL_LINK_STATUS,&ok);
    if(!ok){
        GLint n=0;glGetProgramiv(program,GL_INFO_LOG_LENGTH,&n);
        std::string message(static_cast<size_t>(n>0?n:1),'\0');
        if(n>0)glGetProgramInfoLog(program,n,nullptr,message.data());
        LLOG("GT_OFF_TEST_L LINK_FAILED text=%s",message.c_str());
        glDeleteProgram(program);r.failed=true;return false;
    }
    GLint old=0;glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&old);
    GLuint buffer=0;glGenBuffers(1,&buffer);
    if(!buffer){glDeleteProgram(program);r.failed=true;return false;}
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER,kBins*sizeof(GLuint),
                 nullptr,GL_DYNAMIC_READ);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,static_cast<GLuint>(old));
    r.program=program;r.buffer=buffer;
    r.sampler=glGetUniformLocation(program,"uDepthCopy");
    if(r.sampler<0){
        LLOG("GT_OFF_TEST_L SAMPLER_MISSING");
        r.failed=true;return false;
    }
    LLOG("GT_OFF_TEST_L READY program=%u buffer=%u sampleCadence=%u readOnly=1",
         program,buffer,kCadence);
    return true;
}
void ReadCompleted() {
    if(!r.pending)return;
    GLenum status=glClientWaitSync(r.pending,GL_SYNC_FLUSH_COMMANDS_BIT,0);
    if(status!=GL_ALREADY_SIGNALED && status!=GL_CONDITION_SATISFIED){
        if(status==GL_WAIT_FAILED){
            LLOG("GT_OFF_TEST_L WAIT_FAILED sample=%u",r.samples);
            glDeleteSync(r.pending);r.pending=nullptr;
        }
        return;
    }
    GLint old=0;glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&old);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,r.buffer);
    const GLuint* values=static_cast<const GLuint*>(
        glMapBufferRange(GL_SHADER_STORAGE_BUFFER,0,
                         kBins*sizeof(GLuint),GL_MAP_READ_BIT));
    if(values){
        std::array<GLuint,kBins> a{};
        std::memcpy(a.data(),values,sizeof(a));
        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        LLOG("GT_OFF_TEST_L HIST report=%u total=%u near=%u interior=%u far=%u invalid=%u "
             "missingA=%u partialA=%u opaqueA=%u brightMissing=%u brightInterior=%u "
             "brightFar=%u brightNear=%u H_candidates=%u brightMissingFar=%u "
             "brightMissingNear=%u brightMissingInterior=%u",
             ++r.reports,a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7],a[8],
             a[9],a[10],a[11],a[12],a[13],a[14],a[15]);
    }else LLOG("GT_OFF_TEST_L READ_FAILED sample=%u",r.samples);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,static_cast<GLuint>(old));
    glDeleteSync(r.pending);r.pending=nullptr;
}
}
namespace GraphicsTweaks::Passthrough::BloomOffCopiedDepthProbe {
void Observe(GLuint vao,GLuint copiedDepth) {
    ++r.calls;
    if(r.pending)ReadCompleted();
    if(r.pending || r.samples>=kLimit || r.calls%kCadence!=0)return;
    if(!Ensure() || copiedDepth==0 ||
       glIsTexture(copiedDepth)!=GL_TRUE) return;
    GLint maxUnits=0;
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&maxUnits);
    if(maxUnits<1)return;
    GLint textureUnit=maxUnits-1,oldActive=GL_TEXTURE0,oldArray=0;
    glGetIntegerv(GL_ACTIVE_TEXTURE,&oldActive);
    glActiveTexture(GL_TEXTURE0+textureUnit);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY,&oldArray);
    glBindTexture(GL_TEXTURE_2D_ARRAY,copiedDepth);
    glActiveTexture(static_cast<GLenum>(oldActive));
    GLint previousIndexed=0,previousGlobal=0;
    glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING,kSlot,&previousIndexed);
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING,&previousGlobal);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,r.buffer);
    std::array<GLuint,kBins> zeros{};
    glBufferSubData(GL_SHADER_STORAGE_BUFFER,0,sizeof(zeros),zeros.data());
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER,kSlot,r.buffer);
    // The caller snapshots and restores rendering state. The diagnostics
    // never modify the attachments or the currently-bound framebuffer.
    glUseProgram(r.program);glBindVertexArray(vao);
    glUniform1i(r.sampler,textureUnit);
    glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);glDisable(GL_CULL_FACE);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);glDisable(GL_SAMPLE_COVERAGE);
    glDisable(GL_SAMPLE_MASK);glDisable(GL_RASTERIZER_DISCARD);
    glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
    glDrawArrays(GL_TRIANGLES,0,3);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT|GL_BUFFER_UPDATE_BARRIER_BIT);
    r.pending=glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER,kSlot,
                     static_cast<GLuint>(previousIndexed));
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,static_cast<GLuint>(previousGlobal));
    glActiveTexture(GL_TEXTURE0+textureUnit);
    glBindTexture(GL_TEXTURE_2D_ARRAY,static_cast<GLuint>(oldArray));
    glActiveTexture(static_cast<GLenum>(oldActive));
    ++r.samples;
    LLOG("GT_OFF_TEST_L CAPTURE submitted=%u syncCreated=%d writes=NONE",
         r.samples,r.pending!=nullptr?1:0);
}
}