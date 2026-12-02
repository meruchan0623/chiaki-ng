#include "shadowboost.h"

#include <algorithm>

static struct pl_hook_res boostShadows(void *priv, const struct pl_hook_params *params)
{
    const int percent = *static_cast<const int *>(priv);
    float min_luma, max_luma;
    struct pl_nominal_luma_params luma = {};
    luma.color = &params->color;
    luma.metadata = PL_HDR_METADATA_HDR10;
    luma.scaling = PL_HDR_NORM;
    luma.out_min = &min_luma;
    luma.out_max = &max_luma;
    pl_color_space_nominal_luma_ex(&luma);

    // Convert the display black and a 5%-of-reference-white shadow range into
    // the actual output transfer curve, which may differ from the source's.
    const float shadow_limit = std::min(min_luma + 0.05f, max_luma);
    float black[3] = {min_luma, min_luma, min_luma};
    float limit[3] = {shadow_limit, shadow_limit, shadow_limit};
    pl_color_delinearize(&params->color, black);
    pl_color_delinearize(&params->color, limit);
    const float floor = std::max(black[0], 0.0f);
    const float span = limit[0] - floor;
    if (!(span > 1e-6f))
        return {};

    const float curve[] = {floor, 1.0f / span, 1.5f * percent / 100.0f};
    const struct pl_shader_var variable = {pl_var_vec3("chiaki_shadow_curve"), curve, true};
    struct pl_custom_shader shader = {};
    shader.description = "Chiaki shadow boost";
    shader.input = PL_SHADER_SIG_COLOR;
    shader.output = PL_SHADER_SIG_COLOR;
    shader.variables = &variable;
    shader.num_variables = 1;
    // Use a common gain for channels above black. At maximum strength the
    // quadratic falloff still yields a strictly increasing grayscale ramp.
    shader.body = R"(
        vec3 shadow = max(color.rgb - chiaki_shadow_curve.x, vec3(0.0));
        float peak = max(max(shadow.r, shadow.g), shadow.b);
        float weight = 1.0 - min(peak * chiaki_shadow_curve.y, 1.0);
        color.rgb += shadow * (chiaki_shadow_curve.z * weight * weight);
    )";
    // The shader is modified in place and retains its existing size and metadata.
    struct pl_hook_res result = {};
    result.failed = !pl_shader_custom(params->sh, &shader);
    return result;
}

struct pl_hook makeShadowBoostHook(int &percent)
{
    struct pl_hook hook = {};
    hook.stages = PL_HOOK_PRE_OUTPUT;
    hook.input = PL_HOOK_SIG_COLOR;
    hook.priv = &percent;
    hook.hook = boostShadows;
    hook.signature = 0x434849414b495342ULL; // "CHIAKISB"
    return hook;
}
