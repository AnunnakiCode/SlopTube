// Floating Liquid Glass bottom navigation bar with real OpenGL ES 3 backdrop blur,
// rounded-capsule SDF, deep dark smoked-glass tint, curved specular rim, and 4 stretched tabs
// (Home, Shorts, Subscriptions, You).

#include "app/App.hpp"
#include "app/ui/Strings.hpp"
#include "app/ui/Theme.hpp"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace sloptube::app {
namespace {

struct NavSlot {
    Glyph outline;
    Glyph filled;
    Text label;
    Tab tab;
};

constexpr std::array kSlots{
    NavSlot{Glyph::HomeOutline, Glyph::HomeFilled, Text::Home, Tab::Home},
    NavSlot{Glyph::ShortsOutline, Glyph::ShortsFilled, Text::Shorts, Tab::Shorts},
    NavSlot{Glyph::SubscriptionsOutline, Glyph::SubscriptionsFilled, Text::Subscriptions,
            Tab::Subscriptions},
    NavSlot{Glyph::YouOutline, Glyph::YouFilled, Text::You, Tab::You},
};

constexpr float kBarMarginX = 12.0f;  // dp
constexpr float kBarTopLift = 16.0f;  // dp, stretches capsule up to ~62dp total height
constexpr float kBarBottomPad = 2.0f; // dp above gesture inset
constexpr float kPillInsetX = 6.0f;   // dp horizontal inset inside outer capsule
constexpr float kPillInsetY = 5.0f;   // dp vertical inset for active tab pill
constexpr float kAvatarRing = 1.5f;   // dp
constexpr float kRingGap = 1.5f;      // dp

constexpr ImU32 kActivePillFill = IM_COL32(0xff, 0xff, 0xff, 0x1a);
constexpr ImU32 kPressedPillFill = IM_COL32(0xff, 0xff, 0xff, 0x08);
constexpr ImU32 kActiveCoral = IM_COL32(0xff, 0x45, 0x3a, 0xff);

constexpr const char* kGlassVert = R"(#version 300 es
uniform vec4 uRect; // x0, y0, x1, y1 in NDC
out vec2 vUv;
void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vUv = corner;
    gl_Position = vec4(mix(uRect.xy, uRect.zw, corner), 0.0, 1.0);
})";

constexpr const char* kGlassFrag = R"(#version 300 es
precision mediump float;
uniform sampler2D uBackdrop;
uniform vec2 uSizePx;
uniform float uRadiusPx;
uniform float uBorderPx;
uniform float uBlurPx;
uniform int uStyle;
in vec2 vUv;
out vec4 fragColor;

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

void main() {
    vec2 posPx = vUv * uSizePx;
    vec2 halfSize = uSizePx * 0.5;
    float d = 0.0;
    float mask = 1.0;
    if (uStyle != 2) {
        d = sdRoundBox(posPx - halfSize, halfSize - vec2(0.5), uRadiusPx);
        mask = 1.0 - smoothstep(-0.75, 0.75, d);
        if (mask <= 0.001) {
            discard;
        }
    }

    // 17-tap dual-ring radial frosted blur over the captured backdrop texture.
    vec2 texel = uBlurPx / uSizePx;
    vec3 sum = texture(uBackdrop, vUv).rgb * 0.12;
    const vec2 kInner[8] = vec2[8](
        vec2( 0.50,  0.00), vec2(-0.50,  0.00), vec2( 0.00,  0.50), vec2( 0.00, -0.50),
        vec2( 0.35,  0.35), vec2(-0.35,  0.35), vec2( 0.35, -0.35), vec2(-0.35, -0.35)
    );
    const vec2 kOuter[8] = vec2[8](
        vec2( 1.00,  0.00), vec2(-1.00,  0.00), vec2( 0.00,  1.00), vec2( 0.00, -1.00),
        vec2( 0.71,  0.71), vec2(-0.71,  0.71), vec2( 0.71, -0.71), vec2(-0.71, -0.71)
    );
    for (int i = 0; i < 8; ++i) {
        vec2 uvIn = clamp(vUv + kInner[i] * texel, vec2(0.002), vec2(0.998));
        vec2 uvOut = clamp(vUv + kOuter[i] * texel, vec2(0.002), vec2(0.998));
        sum += texture(uBackdrop, uvIn).rgb * (0.48 / 8.0);
        sum += texture(uBackdrop, uvOut).rgb * (0.40 / 8.0);
    }

    if (uStyle == 2) {
        vec3 frosted = sum * 0.82 + vec3(0.010);
        vec3 glass = mix(frosted, vec3(0.059, 0.059, 0.062), 0.82);
        float edgeFade = smoothstep(1.0, 0.82, vUv.y);
        fragColor = vec4(glass, 0.94 * edgeFade);
        return;
    }

    if (uStyle == 1) {
        float topSheen = (1.0 - vUv.y) * 0.032;
        vec3 frosted = sum * 0.92 + vec3(0.020);
        vec3 glass = mix(frosted, vec3(0.112, 0.118, 0.130), 0.68) + vec3(topSheen);
        float innerHalo = (1.0 - smoothstep(0.0, uRadiusPx * 0.35, max(0.0, -d))) * 0.035;
        glass += vec3(0.88, 0.91, 0.96) * innerHalo;
        float rim = 1.0 - smoothstep(0.0, uBorderPx, abs(d));
        float spec = 0.34 + 0.14 * (1.0 - vUv.y);
        vec3 finalRgb = mix(glass, vec3(0.90, 0.92, 0.96), rim * spec);
        fragColor = vec4(finalRgb, mask * 0.96);
        return;
    }

    // Frosted milky-smoke translucent glass: lets blurred backdrop shine through clearly.
    float topSheen = smoothstep(0.65, 0.0, vUv.y) * 0.065;
    vec3 frosted = sum * 1.10 + vec3(0.055);
    vec3 glass = mix(frosted, vec3(0.145, 0.155, 0.175), 0.44) + vec3(topSheen);

    // Soft Liquid Glass inner refraction glow strongest on the left and right curved ends.
    float endFactor = smoothstep(0.55, 1.0, abs(vUv.x * 2.0 - 1.0));
    float innerHalo = (1.0 - smoothstep(0.0, uRadiusPx * 0.42, max(0.0, -d))) * (0.04 + 0.11 * endFactor);
    glass += vec3(0.86, 0.90, 0.98) * innerHalo;

    // Aspect-correct specular curved glass rim around the capsule and ends.
    vec2 capCenter = vec2(clamp(posPx.x, uRadiusPx, uSizePx.x - uRadiusPx), halfSize.y);
    vec2 capVec = posPx - capCenter;
    vec2 norm = length(capVec) > 0.001 ? normalize(capVec) : vec2(0.0, 1.0);
    float rim = 1.0 - smoothstep(0.0, uBorderPx, abs(d));
    float spec = 0.14 + 0.28 * endFactor
                      + 0.20 * pow(max(0.0, dot(norm, normalize(vec2(-0.65, 0.75)))), 2.0)
                      + 0.16 * pow(max(0.0, dot(norm, normalize(vec2(0.65, -0.75)))), 2.0);
    vec3 finalRgb = mix(glass, vec3(0.90, 0.93, 0.98), rim * clamp(spec, 0.0, 0.72));

    fragColor = vec4(finalRgb, mask * 0.97);
})";

struct GlassCall {
    ImVec2 pillMin{};
    ImVec2 pillMax{};
    float radiusPx = 0.0f;
    float borderPx = 1.0f;
    float blurPx = 14.0f;
    float displayW = 0.0f;
    float displayH = 0.0f;
    std::size_t slot = 0;
    int style = 0;
};

constexpr std::size_t kMaxGlassCalls = 8;
std::array<GlassCall, kMaxGlassCalls> g_glassCalls{};
std::size_t g_glassCallIndex = 0;

struct GlassRenderer {
    EGLContext context = EGL_NO_CONTEXT;
    GLuint program = 0;
    GLuint vao = 0;
    std::array<GLuint, kMaxGlassCalls> textures{};
    std::array<GLint, kMaxGlassCalls> texW{};
    std::array<GLint, kMaxGlassCalls> texH{};
    GLint uRect = -1;
    GLint uBackdrop = -1;
    GLint uSizePx = -1;
    GLint uRadiusPx = -1;
    GLint uBorderPx = -1;
    GLint uBlurPx = -1;
    GLint uStyle = -1;
    bool failed = false;

    static GLuint compile(GLenum type, const char* src) {
        const GLuint shader = glCreateShader(type);
        glShaderSource(shader, 1, &src, nullptr);
        glCompileShader(shader);
        GLint ok = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            glDeleteShader(shader);
            return 0;
        }
        return shader;
    }

    bool ensureInit() {
        const EGLContext current = eglGetCurrentContext();
        if (current == EGL_NO_CONTEXT) {
            return false;
        }
        if (current != context || (program != 0 && glIsProgram(program) == GL_FALSE)) {
            context = current;
            program = 0;
            vao = 0;
            textures.fill(0);
            texW.fill(0);
            texH.fill(0);
            failed = false;
        }
        if (program != 0) {
            return true;
        }
        if (failed) {
            return false;
        }
        const GLuint vs = compile(GL_VERTEX_SHADER, kGlassVert);
        const GLuint fs = compile(GL_FRAGMENT_SHADER, kGlassFrag);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            failed = true;
            return false;
        }
        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
        if (!ok) {
            glDeleteProgram(program);
            program = 0;
            failed = true;
            return false;
        }
        uRect = glGetUniformLocation(program, "uRect");
        uBackdrop = glGetUniformLocation(program, "uBackdrop");
        uSizePx = glGetUniformLocation(program, "uSizePx");
        uRadiusPx = glGetUniformLocation(program, "uRadiusPx");
        uBorderPx = glGetUniformLocation(program, "uBorderPx");
        uBlurPx = glGetUniformLocation(program, "uBlurPx");
        uStyle = glGetUniformLocation(program, "uStyle");

        glGenVertexArrays(1, &vao);
        glGenTextures(static_cast<GLsizei>(kMaxGlassCalls), textures.data());
        for (const GLuint tex : textures) {
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        return true;
    }
};

GlassRenderer g_glass;

void drawGlassCallback(const ImDrawList* /*parent*/, const ImDrawCmd* cmd) {
    const auto* call = static_cast<const GlassCall*>(cmd->UserCallbackData);
    if (call == nullptr || !g_glass.ensureInit() || call->displayW <= 0.0f ||
        call->displayH <= 0.0f || call->pillMin.y >= call->displayH || call->pillMax.y <= 0.0f) {
        return;
    }
    GLint vp[4]{};
    glGetIntegerv(GL_VIEWPORT, vp);
    const int vpW = vp[2];
    const int vpH = vp[3];
    if (vpW <= 0 || vpH <= 0) {
        return;
    }

    const float scaleX = static_cast<float>(vpW) / call->displayW;
    const float scaleY = static_cast<float>(vpH) / call->displayH;

    const int x0 = std::clamp(static_cast<int>(std::floor(call->pillMin.x * scaleX)), 0, vpW - 1);
    const int x1 = std::clamp(static_cast<int>(std::ceil(call->pillMax.x * scaleX)), x0 + 1, vpW);
    const int topY = std::clamp(static_cast<int>(std::floor(call->pillMin.y * scaleY)), 0, vpH - 1);
    const int botY = std::clamp(static_cast<int>(std::ceil(call->pillMax.y * scaleY)), topY + 1, vpH);
    const int w = x1 - x0;
    const int h = botY - topY;
    const int glY = vpH - botY;

    GLint prevProg = 0;
    GLint prevVao = 0;
    GLint prevTex = 0;
    GLint prevActive = 0;
    const GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint prevScissorBox[4]{};
    glGetIntegerv(GL_SCISSOR_BOX, prevScissorBox);
    const GLboolean prevDepth = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean prevCull = glIsEnabled(GL_CULL_FACE);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);

    const std::size_t slot = call->slot % kMaxGlassCalls;
    glBindTexture(GL_TEXTURE_2D, g_glass.textures[slot]);
    if (g_glass.texW[slot] != w || g_glass.texH[slot] != h) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        g_glass.texW[slot] = w;
        g_glass.texH[slot] = h;
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x0, glY, w, h);

    const float ndcX0 = (static_cast<float>(x0) / static_cast<float>(vpW)) * 2.0f - 1.0f;
    const float ndcX1 = (static_cast<float>(x1) / static_cast<float>(vpW)) * 2.0f - 1.0f;
    const float ndcY0 = (static_cast<float>(glY) / static_cast<float>(vpH)) * 2.0f - 1.0f;
    const float ndcY1 = (static_cast<float>(glY + h) / static_cast<float>(vpH)) * 2.0f - 1.0f;

    const int clipX0 = std::clamp(static_cast<int>(std::floor(cmd->ClipRect.x * scaleX)), 0, vpW);
    const int clipX1 = std::clamp(static_cast<int>(std::ceil(cmd->ClipRect.z * scaleX)), 0, vpW);
    const int clipTopY = std::clamp(static_cast<int>(std::floor(cmd->ClipRect.y * scaleY)), 0, vpH);
    const int clipBotY = std::clamp(static_cast<int>(std::ceil(cmd->ClipRect.w * scaleY)), 0, vpH);
    if (clipX1 <= clipX0 || clipBotY <= clipTopY) {
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
        glActiveTexture(static_cast<GLenum>(prevActive));
        return;
    }
    glEnable(GL_SCISSOR_TEST);
    glScissor(clipX0, vpH - clipBotY, clipX1 - clipX0, clipBotY - clipTopY);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glUseProgram(g_glass.program);
    glUniform4f(g_glass.uRect, ndcX0, ndcY0, ndcX1, ndcY1);
    glUniform1i(g_glass.uBackdrop, 0);
    glUniform2f(g_glass.uSizePx, static_cast<float>(w), static_cast<float>(h));
    glUniform1f(g_glass.uRadiusPx, call->radiusPx * scaleY);
    glUniform1f(g_glass.uBorderPx, call->borderPx * scaleY);
    glUniform1f(g_glass.uBlurPx, call->blurPx * scaleY);
    glUniform1i(g_glass.uStyle, call->style);

    glBindVertexArray(g_glass.vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindVertexArray(static_cast<GLuint>(prevVao));
    glUseProgram(static_cast<GLuint>(prevProg));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prevTex));
    glActiveTexture(static_cast<GLenum>(prevActive));
    glScissor(prevScissorBox[0], prevScissorBox[1], prevScissorBox[2], prevScissorBox[3]);
    if (!prevScissor) {
        glDisable(GL_SCISSOR_TEST);
    }
    if (prevDepth) {
        glEnable(GL_DEPTH_TEST);
    }
    if (prevCull) {
        glEnable(GL_CULL_FACE);
    }
}

} // namespace

void drawLiquidGlassRect(ImDrawList* dl, ImVec2 min, ImVec2 max, float radiusPx, float borderPx,
                         float blurPx, GlassStyle style) {
    const float displayW = ImGui::GetIO().DisplaySize.x;
    const float displayH = ImGui::GetIO().DisplaySize.y;
    if (dl == nullptr || min.y >= displayH || max.y <= 0.0f || max.x <= min.x || max.y <= min.y) {
        return;
    }
    const std::size_t slot = g_glassCallIndex % kMaxGlassCalls;
    ++g_glassCallIndex;
    g_glassCalls[slot] = GlassCall{
        .pillMin = min,
        .pillMax = max,
        .radiusPx = radiusPx,
        .borderPx = borderPx,
        .blurPx = blurPx,
        .displayW = displayW,
        .displayH = displayH,
        .slot = slot,
        .style = static_cast<int>(style),
    };
    dl->AddCallback(drawGlassCallback, &g_glassCalls[slot]);
}

void App::drawNavigationBar(Frame& frame, ImVec2 origin, float width) {
    const Canvas& c = frame.canvas;
    ImDrawList* dl = c.list();
    const float height = c.dp(theme::kBottomBarHeight);
    const ImVec2 areaMax{origin.x + width, origin.y + height + m_insets.bottom};

    const ImU32 fadeTop = IM_COL32(0x0f, 0x0f, 0x0f, 0x00);
    const ImU32 fadeBot = IM_COL32(0x0f, 0x0f, 0x0f, 0x18);
    dl->AddRectFilledMultiColor({origin.x, origin.y - c.dp(18)}, areaMax, fadeTop, fadeTop, fadeBot,
                                fadeBot);

    const float padX = c.dp(kBarMarginX);
    const ImVec2 pillMin{origin.x + padX, origin.y - c.dp(kBarTopLift)};
    const ImVec2 pillMax{origin.x + width - padX, origin.y + height - c.dp(kBarBottomPad)};
    const float pillW = pillMax.x - pillMin.x;
    const float pillH = pillMax.y - pillMin.y;
    const float pillR = pillH * 0.5f;

    drawLiquidGlassRect(dl, pillMin, pillMax, pillR, c.dp(1.20f), c.dp(19.0f));

    const auto accounts = m_session.accounts();
    const float insetX = c.dp(kPillInsetX);
    const float insetY = c.dp(kPillInsetY);
    const float innerW = pillW - insetX * 2.0f;
    const float slotW = innerW / static_cast<float>(kSlots.size());
    const float iconY = pillMin.y + pillH * 0.37f;
    const float labelY = pillMin.y + pillH * 0.76f;

    for (std::size_t index = 0; index < kSlots.size(); ++index) {
        const NavSlot& item = kSlots[index];
        const float x = pillMin.x + insetX + slotW * static_cast<float>(index);
        const ImVec2 slotMin{x + c.dp(2.0f), pillMin.y + insetY};
        const ImVec2 slotMax{x + slotW - c.dp(2.0f), pillMax.y - insetY};
        const float centerX = x + slotW * 0.5f;

        const bool selected = (m_tab == item.tab);
        const bool pressed = frame.touch.pressed(slotMin, slotMax);
        const float slotR = (slotMax.y - slotMin.y) * 0.5f;

        if (selected || pressed) {
            dl->AddRectFilled(slotMin, slotMax, selected ? kActivePillFill : kPressedPillFill,
                              slotR, ImDrawFlags_RoundCornersAll);
            if (pressed) {
                frame.animating = true;
            }
        }

        const ImU32 inkColor = selected ? kActiveCoral : IM_COL32_WHITE;
        const ImVec2 iconCenter{centerX, iconY};
        if (item.tab == Tab::You && !accounts.empty()) {
            const auto& me = accounts[std::min(m_session.activeAccount(), accounts.size() - 1)];
            drawAvatar(frame, me.photo, me.name, iconCenter, theme::kIconSize);
            if (selected) {
                dl->AddCircle(iconCenter,
                              c.dp(theme::kIconSize * 0.5f + kRingGap + kAvatarRing * 0.5f),
                              kActiveCoral, 0, c.dp(kAvatarRing));
            }
        } else {
            m_icons->draw(dl, selected ? item.filled : item.outline, iconCenter, inkColor);
        }

        const std::string_view label = tr(item.label);
        const ImVec2 extent = c.measure(theme::kNavLabelSize, label);
        c.text({centerX - extent.x * 0.5f, labelY - extent.y * 0.5f}, theme::kNavLabelSize,
               inkColor, label);

        if (frame.touch.tapped(slotMin, slotMax)) {
            later([this, tab = item.tab] { selectTab(tab); });
        }
    }
}

} // namespace sloptube::app
