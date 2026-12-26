#include "app/media/VideoSurface.hpp"

#include "app/media/Log.hpp"

#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/log.h>

#include <algorithm>
#include <array>

namespace sloptube::app::media {
namespace {

// Full-screen-quad vertices are generated in the shader from gl_VertexID; no buffers needed.
constexpr const char* kVertexShader = R"(#version 300 es
uniform vec4 uRect; // x0, y0, x1, y1 in NDC
uniform vec4 uUv;   // u0, v0, u1, v1
out vec2 vUv;
out vec2 vLocal;
void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vLocal = corner;
    vUv = mix(uUv.xy, uUv.zw, corner);
    gl_Position = vec4(mix(uRect.xy, uRect.zw, corner), 0.0, 1.0);
})";

constexpr const char* kFragmentShader = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES uTexture;
uniform vec2 uSize;
uniform float uRadius;
in vec2 vUv;
in vec2 vLocal;
out vec4 color;
void main() {
    vec4 tex = texture(uTexture, vUv);
    if (uRadius <= 0.5) {
        color = tex;
        return;
    }
    vec2 halfSize = uSize * 0.5;
    vec2 p = (vLocal - 0.5) * uSize;
    float r = clamp(uRadius, 0.0, min(halfSize.x, halfSize.y));
    vec2 q = abs(p) - (halfSize - vec2(r));
    float dist = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
    float aa = max(fwidth(dist), 0.75);
    float alpha = 1.0 - smoothstep(-aa, aa, dist);
    if (alpha <= 0.001) {
        discard;
    }
    color = vec4(tex.rgb, alpha);
})";

constexpr const char* kAmbientFragmentShader = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES uTexture;
uniform vec4 uFrameUv; // visible frame UV bounds (u0, v0, u1, v1)
uniform float uTopEdge; // 0.0 = bottom glow (under video), 1.0 = top status bar glow
in vec2 vUv;           // 0..1 across quad
out vec4 color;

vec3 sampleZone(float uStart, float uEnd, float vMin, float vMax) {
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int ix = 0; ix < 4; ++ix) {
        float u = mix(uFrameUv.x, uFrameUv.z, mix(uStart, uEnd, (float(ix) + 0.5) / 4.0));
        for (int iy = 0; iy < 4; ++iy) {
            float fy = mix(vMin, vMax, (float(iy) + 0.5) / 4.0);
            float v = mix(uFrameUv.y, uFrameUv.w, fy);
            vec3 c = texture(uTexture, vec2(u, v)).rgb;
            // Weight more vibrant pixels higher (like YouTube's dominant-color ambient glow)
            // so dark backgrounds don't wash out rich stage/scene hues to gray.
            float maxC = max(c.r, max(c.g, c.b));
            float minC = min(c.r, min(c.g, c.b));
            float sat = maxC - minC;
            float w = 0.35 + sat * 2.2 + maxC * 0.4;
            sum += c * w;
            total += w;
        }
    }
    return sum / max(total, 0.001);
}

void main() {
    float vMin = mix(0.18, 0.04, uTopEdge);
    float vMax = mix(0.95, 0.80, uTopEdge);

    // 3 broad horizontal averages — completely smooth, zero vertical stripes.
    vec3 cLeft = sampleZone(0.04, 0.44, vMin, vMax);
    vec3 cMid = sampleZone(0.25, 0.75, vMin, vMax);
    vec3 cRight = sampleZone(0.56, 0.96, vMin, vMax);

    float tL = smoothstep(0.0, 0.55, vUv.x);
    float tR = smoothstep(0.45, 1.0, vUv.x);
    vec3 col = mix(mix(cLeft, cMid, tL), cRight, tR);

    // Boost saturation gently for that velvety YouTube ambient look over #0f0f0f.
    float luma = dot(col, vec3(0.299, 0.587, 0.114));
    col = clamp(mix(vec3(luma), col, 1.50), 0.0, 1.0);

    float alpha;
    if (uTopEdge > 0.5) {
        // Status bar above the video: soft, even tint gently fuller near the video edge.
        float fade = mix(0.92, 0.62, vUv.y);
        alpha = 0.46 * fade;
    } else {
        // Below the video: rich behind title/buttons/comments, silky fade into #0f0f0f.
        float fadeY = smoothstep(0.0, 1.0, vUv.y);
        fadeY = pow(fadeY, 1.55);
        alpha = 0.46 * fadeY;
    }

    float dither = (fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5) * (1.0 / 255.0);
    color = vec4(clamp(col + dither, 0.0, 1.0), alpha);
})";

GLuint compile(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    return shader;
}

const auto kGetClientBuffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
    eglGetProcAddress("eglGetNativeClientBufferANDROID"));
const auto kCreateImage =
    reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
const auto kDestroyImage =
    reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
const auto kTargetTexture = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
    eglGetProcAddress("glEGLImageTargetTexture2DOES"));

} // namespace

VideoSurface::VideoSurface(EGLDisplay display)
    : m_display(display) {
    const GLuint vertex = compile(GL_VERTEX_SHADER, kVertexShader);
    const GLuint fragment = compile(GL_FRAGMENT_SHADER, kFragmentShader);
    m_program = glCreateProgram();
    glAttachShader(m_program, vertex);
    glAttachShader(m_program, fragment);
    glLinkProgram(m_program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    m_rectLocation = glGetUniformLocation(m_program, "uRect");
    m_uvLocation = glGetUniformLocation(m_program, "uUv");
    m_sizeLocation = glGetUniformLocation(m_program, "uSize");
    m_radiusLocation = glGetUniformLocation(m_program, "uRadius");

    const GLuint ambVertex = compile(GL_VERTEX_SHADER, kVertexShader);
    const GLuint ambFragment = compile(GL_FRAGMENT_SHADER, kAmbientFragmentShader);
    m_ambientProgram = glCreateProgram();
    glAttachShader(m_ambientProgram, ambVertex);
    glAttachShader(m_ambientProgram, ambFragment);
    glLinkProgram(m_ambientProgram);
    glDeleteShader(ambVertex);
    glDeleteShader(ambFragment);
    m_ambientRectLocation = glGetUniformLocation(m_ambientProgram, "uRect");
    m_ambientUvLocation = glGetUniformLocation(m_ambientProgram, "uUv");
    m_ambientFrameUvLocation = glGetUniformLocation(m_ambientProgram, "uFrameUv");
    m_ambientTopEdgeLocation = glGetUniformLocation(m_ambientProgram, "uTopEdge");

    glGenTextures(1, &m_texture);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

VideoSurface::~VideoSurface() {
    release();
    glDeleteTextures(1, &m_texture);
    glDeleteProgram(m_program);
    glDeleteProgram(m_ambientProgram);
}

bool VideoSurface::update(AImageReader* reader) {
    if (reader == nullptr) {
        return false;
    }
    AImage* image = nullptr;
    if (AImageReader_acquireLatestImage(reader, &image) != AMEDIA_OK || image == nullptr) {
        return false;
    }
    AHardwareBuffer* buffer = nullptr;
    AImage_getHardwareBuffer(image, &buffer);
    constexpr std::array<EGLint, 3> kAttributes{EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR eglImage = kCreateImage(m_display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                        kGetClientBuffer(buffer), kAttributes.data());
    if (eglImage == EGL_NO_IMAGE_KHR) {
        AImage_delete(image);
        return false;
    }
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
    kTargetTexture(GL_TEXTURE_EXTERNAL_OES, eglImage);

    // The previous frame can go only once the texture points at the new one.
    release();
    m_image = image;
    m_eglImage = eglImage;

    AHardwareBuffer_Desc description{};
    AHardwareBuffer_describe(buffer, &description);
    AImageCropRect crop{};
    AImage_getCropRect(image, &crop);
    const auto width = static_cast<float>(description.width);
    const auto height = static_cast<float>(description.height);
    m_uv = {static_cast<float>(crop.left) / width, static_cast<float>(crop.top) / height,
            static_cast<float>(crop.right) / width, static_cast<float>(crop.bottom) / height};
    if (crop.right - crop.left != m_frameWidth || crop.bottom - crop.top != m_frameHeight) {
        m_frameWidth = crop.right - crop.left;
        m_frameHeight = crop.bottom - crop.top;
        __android_log_print(ANDROID_LOG_INFO, kLogTag, "presenting %dx%d frames", m_frameWidth,
                            m_frameHeight);
    }
    const auto visibleHeight = static_cast<float>(crop.bottom - crop.top);
    if (visibleHeight > 0) {
        m_aspect = static_cast<float>(crop.right - crop.left) / visibleHeight;
    }
    return true;
}

void VideoSurface::release() {
    if (m_eglImage != EGL_NO_IMAGE_KHR) {
        kDestroyImage(m_display, m_eglImage);
        m_eglImage = EGL_NO_IMAGE_KHR;
    }
    if (m_image != nullptr) {
        AImage_delete(m_image);
        m_image = nullptr;
    }
}

void VideoSurface::draw(ImDrawList* list, ImVec2 min, ImVec2 max, float zoom, float rounding) {
    if (m_image == nullptr) {
        return;
    }
    // Letterbox: fit the frame's aspect ratio inside the box, then zoom.
    float width = max.x - min.x;
    float height = width / m_aspect;
    if (height > max.y - min.y) {
        height = max.y - min.y;
        width = height * m_aspect;
    }
    width *= zoom;
    height *= zoom;
    const ImVec2 origin{min.x + (max.x - min.x - width) * 0.5f,
                        min.y + (max.y - min.y - height) * 0.5f};

    // Crop to the box, taking the same fraction off the texture coordinates.
    const float left = std::max(origin.x, min.x);
    const float top = std::max(origin.y, min.y);
    const float right = std::min(origin.x + width, max.x);
    const float bottom = std::min(origin.y + height, max.y);
    if (right <= left || bottom <= top) {
        return;
    }
    const auto u = [&](float x) { return m_uv.x + (m_uv.z - m_uv.x) * (x - origin.x) / width; };
    const auto v = [&](float y) { return m_uv.y + (m_uv.w - m_uv.y) * (y - origin.y) / height; };
    m_drawUv = {u(left), v(top), u(right), v(bottom)};

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const auto ndcX = [&](float x) { return x / display.x * 2.0f - 1.0f; };
    const auto ndcY = [&](float y) { return 1.0f - y / display.y * 2.0f; };
    // Bottom-left corner first so the quad's v axis matches the buffer's top-down rows.
    m_rect = {ndcX(left), ndcY(bottom), ndcX(right), ndcY(top)};
    m_drawSize = {right - left, bottom - top};
    m_drawRadius = std::max(0.0f, rounding);

    list->AddCallback(&VideoSurface::renderCallback, this);
    list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
}

float VideoSurface::fillZoom(ImVec2 min, ImVec2 max) const {
    const float box = (max.x - min.x) / (max.y - min.y);
    return box > m_aspect ? box / m_aspect : m_aspect / box;
}

void VideoSurface::renderCallback(const ImDrawList*, const ImDrawCmd* command) {
    static_cast<const VideoSurface*>(command->UserCallbackData)->render();
}

void VideoSurface::drawAmbient(ImDrawList* list, ImVec2 min, ImVec2 max, bool topEdge) {
    if (m_image == nullptr || max.x <= min.x || max.y <= min.y) {
        return;
    }
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (display.x <= 0 || display.y <= 0) {
        return;
    }
    const auto ndcX = [&](float x) { return x / display.x * 2.0f - 1.0f; };
    const auto ndcY = [&](float y) { return 1.0f - y / display.y * 2.0f; };
    const ImVec4 rect{ndcX(min.x), ndcY(max.y), ndcX(max.x), ndcY(min.y)};
    if (topEdge) {
        m_ambientTopRect = rect;
        list->AddCallback(&VideoSurface::renderAmbientTopCallback, this);
    } else {
        m_ambientRect = rect;
        list->AddCallback(&VideoSurface::renderAmbientCallback, this);
    }
    list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState, nullptr);
}

void VideoSurface::renderAmbientCallback(const ImDrawList*, const ImDrawCmd* command) {
    static_cast<const VideoSurface*>(command->UserCallbackData)->renderAmbient(false);
}

void VideoSurface::renderAmbientTopCallback(const ImDrawList*, const ImDrawCmd* command) {
    static_cast<const VideoSurface*>(command->UserCallbackData)->renderAmbient(true);
}

void VideoSurface::render() const {
    glDisable(GL_SCISSOR_TEST);
    if (m_drawRadius > 0.5f) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glDisable(GL_BLEND);
    }
    glUseProgram(m_program);
    glUniform4f(m_rectLocation, m_rect.x, m_rect.y, m_rect.z, m_rect.w);
    // Flip v: the quad's first row is the bottom of the frame.
    glUniform4f(m_uvLocation, m_drawUv.x, m_drawUv.w, m_drawUv.z, m_drawUv.y);
    glUniform2f(m_sizeLocation, m_drawSize.x, m_drawSize.y);
    glUniform1f(m_radiusLocation, m_drawRadius);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void VideoSurface::renderAmbient(bool topEdge) const {
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(m_ambientProgram);
    const ImVec4& rect = topEdge ? m_ambientTopRect : m_ambientRect;
    glUniform4f(m_ambientRectLocation, rect.x, rect.y, rect.z, rect.w);
    glUniform4f(m_ambientUvLocation, 0.0f, 0.0f, 1.0f, 1.0f);
    glUniform4f(m_ambientFrameUvLocation, m_uv.x, m_uv.y, m_uv.z, m_uv.w);
    glUniform1f(m_ambientTopEdgeLocation, topEdge ? 1.0f : 0.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, m_texture);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

} // namespace sloptube::app::media
