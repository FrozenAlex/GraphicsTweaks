"""Run the production GLES alpha shaders on two distinct synthetic eye buffers.

Requires Mesa GLES 3.2 with OVR_multiview2, PyOpenGL and NumPy.
"""
import ctypes
import os
from pathlib import Path
import re

os.environ.setdefault("PYOPENGL_PLATFORM", "egl")
os.environ.setdefault("EGL_PLATFORM", "surfaceless")
os.environ.setdefault("LIBGL_ALWAYS_SOFTWARE", "1")
import numpy as np
from OpenGL import EGL, GL as gl
from OpenGL.GL.shaders import compileProgram, compileShader

src = Path(__file__).resolve().parents[2] / "src/Passthrough"


def shaders(file):
    return dict(re.findall(r'(\w+)\s*=\s*R"GLSL\((.*?)\)GLSL"', (src / file).read_text(), re.S))


display = EGL.eglGetDisplay(EGL.EGL_DEFAULT_DISPLAY)
EGL.eglInitialize(display, None, None)
EGL.eglBindAPI(EGL.EGL_OPENGL_ES_API)
context = EGL.eglCreateContext(display, None, EGL.EGL_NO_CONTEXT,
                               [EGL.EGL_CONTEXT_CLIENT_VERSION, 3, EGL.EGL_NONE])
EGL.eglMakeCurrent(display, EGL.EGL_NO_SURFACE, EGL.EGL_NO_SURFACE, context)
print(gl.glGetString(gl.GL_VERSION).decode(), gl.glGetString(gl.GL_RENDERER).decode())
assert b'GL_OVR_multiview2' in gl.glGetString(gl.GL_EXTENSIONS).split()
multiview = ctypes.CFUNCTYPE(None, ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_int,
                             ctypes.c_int, ctypes.c_int)(EGL.eglGetProcAddress(b"glFramebufferTextureMultiviewOVR"))
gl.glBindFramebuffer(gl.GL_FRAMEBUFFER, gl.glGenFramebuffers(1))
gl.glBindVertexArray(gl.glGenVertexArrays(1))
# Empty, solid, UI over empty, HD core over UI, foreground in front of a
# wall, translucent normal wall. Reverse their order for the second eye.
width = 6
gl.glViewport(0, 0, width, 1)
scene = np.zeros((2, 1, width, 4), dtype=np.uint8)
scene[0, :, :, :3] = [23, 59, 101]
scene[0, :, -1, 3] = 191
scene[1] = scene[0, :, ::-1]
scene[1, :, :, :3] = [207, 156, 45]
ui = np.zeros_like(scene)
ui[0, 0, 2:4, 3] = 158
ui[1] = ui[0, :, ::-1]


def stereo(values):
    return np.array([values, values[::-1]], dtype=np.float32).reshape(2, 1, width)


depth = stereo([1, .5, 1, .5, .25, 1])
wall = stereo([1, 1, 1, .4, .4, 1])
expected = stereo([0, 255, 158, 128, 255, 191])
target = gl.GL_TEXTURE_2D_ARRAY


def texture(unit, data):
    gl.glActiveTexture(gl.GL_TEXTURE0 + unit)
    name = gl.glGenTextures(1)
    gl.glBindTexture(target, name)
    rgba = data.dtype == np.uint8
    gl.glTexImage3D(target, 0, gl.GL_RGBA8 if rgba else gl.GL_R32F, width, 1, 2, 0,
                    gl.GL_RGBA if rgba else gl.GL_RED, gl.GL_UNSIGNED_BYTE if rgba else gl.GL_FLOAT, data)
    gl.glTexParameteri(target, gl.GL_TEXTURE_MIN_FILTER, gl.GL_NEAREST)
    gl.glTexParameteri(target, gl.GL_TEXTURE_MAG_FILTER, gl.GL_NEAREST)
    return name


for unit, image in enumerate((scene, depth, wall, ui)):
    texture(unit, image)


def check(label, vertex, fragment, *, bloom, fused, stereo_draw):
    program = compileProgram(compileShader(vertex, gl.GL_VERTEX_SHADER),
                             compileShader(fragment, gl.GL_FRAGMENT_SHADER), validate=False)
    gl.glUseProgram(program)
    values = {"Scene": 0, "Depth": 1, "WallDepth": 2, "HDWallDepth": 2, "UI": 3,
              "HaveDepth": 1, "HaveWall": 1, "HaveHDWall": 1, "HaveUI": 1,
              "SceneDepthSolidEnabled": 1, "Enabled": 1}
    for key, value in values.items():
        for prefix in ("u", "u_GT_BloomFuse"):
            gl.glUniform1i(gl.glGetUniformLocation(program, prefix + key), value)
    # The mock bloom compositor swaps red and blue. An accidental source
    # color copy in the overlay would undo that swap.
    rgb = scene[..., [2, 1, 0, 3]].copy() if bloom else scene.copy()
    output = texture(4, np.zeros_like(scene) if fused else rgb)
    gl.glColorMask(fused, fused, fused, True)
    if not bloom and not fused:
        gl.glEnable(gl.GL_BLEND)
        gl.glBlendEquationSeparate(gl.GL_FUNC_ADD, gl.GL_MAX)
        gl.glBlendFuncSeparate(gl.GL_ONE, gl.GL_ZERO, gl.GL_ONE, gl.GL_ONE)
    else:
        gl.glDisable(gl.GL_BLEND)
    for eye in range(1 if stereo_draw else 2):
        if stereo_draw:
            multiview(gl.GL_DRAW_FRAMEBUFFER, gl.GL_COLOR_ATTACHMENT0, output, 0, 0, 2)
        else:
            gl.glFramebufferTextureLayer(gl.GL_DRAW_FRAMEBUFFER, gl.GL_COLOR_ATTACHMENT0, output, 0, eye)
            gl.glUniform1i(gl.glGetUniformLocation(program, "uLayer" if bloom else "uEye"), eye)
        assert gl.glCheckFramebufferStatus(gl.GL_DRAW_FRAMEBUFFER) == gl.GL_FRAMEBUFFER_COMPLETE
        gl.glDrawArrays(gl.GL_TRIANGLES, 0, 3)
    actual = np.empty_like(scene)
    for eye in range(2):
        gl.glFramebufferTextureLayer(gl.GL_FRAMEBUFFER, gl.GL_COLOR_ATTACHMENT0, output, 0, eye)
        gl.glReadPixels(0, 0, width, 1, gl.GL_RGBA, gl.GL_UNSIGNED_BYTE, actual[eye])
    np.testing.assert_array_equal(actual[..., :3], rgb[..., :3])
    np.testing.assert_allclose(actual[..., 3], expected, atol=1)
    print(label, "passed")


on = shaders("MainEffectAlpha.cpp")
off = shaders("BloomOffAlphaExperiment.cpp")
blit = shaders("BloomOffFusedBlit.cpp")
fusion = shaders("BloomOnMainEffectFusion.cpp")
check("Bloom on, per eye", on["kVertexSource"], on["kFragmentSource"],
      bloom=True, fused=False, stereo_draw=False)
check("Bloom off, per eye", off["kVertex"], off["kFragment"],
      bloom=False, fused=False, stereo_draw=False)
mv = on["kFragmentSource"].replace("uniform int uLayer;", "flat in highp int vLayer;").replace("uLayer", "vLayer")
check("Bloom on, multiview overlay", on["kMultiviewVertexSource"], mv,
      bloom=True, fused=False, stereo_draw=True)
check("Bloom off, fused CoreBlit", blit["kVert"], blit["kFrag"],
      bloom=False, fused=True, stereo_draw=True)
fake_main = """#version 320 es
#extension GL_OVR_multiview2 : require
precision highp float;
uniform highp sampler2DArray uScene;
layout(location=0) out vec4 SV_Target0;
void GT_BloomOriginalMain() {
    SV_Target0 = texelFetch(uScene, ivec3(ivec2(gl_FragCoord.xy), int(gl_ViewID_OVR)), 0).bgra;
}
"""
check("Bloom on, fused MainEffect", blit["kVert"], fake_main + fusion["kFusionAppend"],
      bloom=True, fused=True, stereo_draw=True)
