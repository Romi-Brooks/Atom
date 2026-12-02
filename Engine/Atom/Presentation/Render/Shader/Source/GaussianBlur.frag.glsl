#version 450

// Separable screen-space Gaussian. The horizontal pass writes a temporary
// texture. The vertical pass optionally masks the final composite.
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 2, binding = 0) uniform sampler2D uScene;

// SDL_GPU fragment uniform buffers use set 3, binding 0.
layout(set = 3, binding = 0, std140) uniform BlurParams {
    float uRadius;
    float uCornerRadius;
    float uFeather;
    float uMaskEnabled;
    vec4 uRegion; // normalized x, y, width, height in top-left coordinates
    float uVertical;
};

void main() {
    const vec2 pixelSize = vec2(textureSize(uScene, 0));
    const vec2 axis = (uVertical > 0.5 ? vec2(0.0, 1.0) : vec2(1.0, 0.0)) / pixelSize;
    // Match the approximate spread of the previous kernel. Sample adjacent
    // texels so large blur radii keep a continuous result. The backend uses the
    // same maximum footprint to expand the intermediate pass's scissor.
    const float sigma = max(uRadius * 1.85, 0.01);
    const int radius = int(min(ceil(3.0 * sigma), 64.0));
    const float ratioStep = exp(-1.0 / (sigma * sigma));
    float ratio = sqrt(ratioStep);
    float weight = 1.0;
    float sum = 1.0;
    vec4 result = texture(uScene, vUv);
    for (int i = 1; i <= radius; i += 2) {
        const float first = weight * ratio;
        ratio *= ratioStep;
        const float second = i < radius ? first * ratio : 0.0;
        ratio *= ratioStep;
        weight = second;
        const float combined = first + second;
        if (combined < 0.000001)
            break;
        // A linear lookup at the weighted midpoint combines two adjacent taps.
        const vec2 offset = axis * (float(i) + second / combined);
        result += (texture(uScene, vUv + offset) + texture(uScene, vUv - offset)) * combined;
        sum += 2.0 * combined;
    }

    // vUv already follows the top-left framebuffer coordinate system used by
    // the fullscreen triangle. Only texture sampling needs the backend's
    // orientation handling; the mask must not be flipped a second time.
    const vec2 maskUv = vUv;
    float mask = 1.0;
    if (uMaskEnabled > 0.5) {
        // Optional rounded-rectangle region mask (see ChromaticAberration).
        const vec2 p = maskUv * pixelSize - (uRegion.xy + 0.5 * uRegion.zw) * pixelSize;
        const vec2 halfExtent = 0.5 * uRegion.zw * pixelSize;
        const float corner = min(uCornerRadius, min(halfExtent.x, halfExtent.y));
        const vec2 q = abs(p) - (halfExtent - vec2(corner));
        const float signedDistance = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - corner;
        const float feather = max(uFeather, 0.5);
        mask = 1.0 - smoothstep(-feather, feather, signedDistance);
    }
    // Offscreen 2D drawing stores premultiplied color.
    outColor = result * (mask / sum);
}
