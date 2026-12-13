// SPDX-License-Identifier: GPL-3.0-or-later
// Compiled in the renderer's own EGL context. Both device paths store straight
// RGBA bytes after every covered primitive; masks accumulate byte coverage in R.
std::string psb_vertex_shader(bool pls, bool gradient) {
    std::string s = pls ? "#version 300 es\nin vec4 meshVertex;\nout highp vec2 uv;\n"
                        : "attribute vec4 meshVertex;\nvarying highp vec2 uv;\n";
    if (gradient) s += pls ? "in vec4 meshColor; out highp vec4 vertexTint;\n"
                           : "attribute vec4 meshColor; varying highp vec4 vertexTint;\n";
    s += R"(
uniform highp vec2 canvas;
void main() {
    gl_Position = vec4(meshVertex.x*2.0/canvas.x-1.0, 1.0-meshVertex.y*2.0/canvas.y, 0.0, 1.0);
    uv = meshVertex.zw;
)";
    if (gradient) s += "    vertexTint = meshColor;\n";
    return s + "}\n";
}
std::string psb_fragment_shader(bool pls, unsigned slots, bool fetch, bool gradient) {
    std::string s = pls
        ? "#version 300 es\n#extension GL_ANGLE_shader_pixel_local_storage : require\n"
          "precision highp float; precision highp int;\nin highp vec2 uv;\n"
          "layout(binding=0,rgba8) uniform highp pixelLocalANGLE dst;\n#define SAMPLE texture\n"
        : "precision highp float; precision highp int;\nvarying highp vec2 uv;\n"
          "#define SAMPLE texture2D\n";
    if (fetch) s.insert(0, "#extension GL_EXT_shader_framebuffer_fetch : require\n");
    if (gradient) {
        s += pls ? "in highp vec4 vertexTint;\n" : "varying highp vec4 vertexTint;\n";
        // A binary32 interpolator can straddle an exact half-byte at pixel
        // centers. Keep 12 fractional byte bits before RGBA8 compositing.
        s += "#define VERTEX_COLOR\n#define MATERIAL_GAIN (gain * (floor(vertexTint*4096.0+0.5)/(255.0*4096.0)))\n";
    } else s += "#define MATERIAL_GAIN gain\n";
    s += R"(
uniform highp sampler2D atlas;
uniform highp sampler2D backdrop;
uniform vec4 tile, gain;
uniform vec2 atlasSize, canvas;
uniform vec4 captureRect, blurWeights;
uniform vec4 mosaic;
uniform vec3 blurOffsets;
uniform vec2 blurAxis;
uniform float gray, opacity;
uniform int op, clipCount;
uniform bool maskDraw, smoothing, compressedAtlas;
vec3 destinationColor(vec2 pos) {
    // Convert nearest coordinates to texel centers before normalization.
    // This avoids device-dependent rounding when a snapped cell lands on an edge.
    if (op == 268) pos = floor(pos) + 0.5;
    vec2 p = clamp(pos, captureRect.xy + 0.5, captureRect.xy + captureRect.zw - 0.5);
    return SAMPLE(backdrop, p / canvas).rgb;
}
vec3 spatialColor(vec2 pos, vec3 center) {
    if (op == 268) {
        if (mosaic.w != 0.0) {
            vec2 corner = captureRect.xy + 0.5 + mosaic.yz * (captureRect.zw - 1.0);
            return SAMPLE(backdrop, corner / canvas).rgb;
        }
        vec2 snapped = ceil((pos - captureRect.xy) / mosaic.x) * mosaic.x;
        return destinationColor(captureRect.xy + snapped + mosaic.yz);
    }
    vec3 filtered = center * blurWeights.x;
    for (int i = 0; i < 3; ++i) {
        float weight = blurWeights[i + 1];
        if (weight > 0.0) {
            vec2 delta = blurAxis * blurOffsets[i];
            filtered += destinationColor(pos + delta) * weight;
            filtered += destinationColor(pos - delta) * weight;
        }
    }
    return filtered;
}
float soft(float d,float s) {
    float exponent = s > 0.5 ? 0.5/s : 2.0*(1.0-s);
    return d == 0.0 ? (exponent == 0.0 ? 1.0 : 0.0) : pow(d,exponent);
}
float channel(float d,float s,float luma) {
    if(op==3) return d*s;
    if(op==4) return 1.0-(1.0-d)*(1.0-s);
    if(op==256) return min(1.0,d+s);
    if(op==257) return max(0.0,d+s-1.0);
    if(op==258) return d<0.5 ? 2.0*d*s : 1.0-2.0*(1.0-d)*(1.0-s);
    if(op==259) return s<0.5 ? 2.0*d*s : 1.0-2.0*(1.0-d)*(1.0-s);
    if(op==260) return soft(d,s);
    if(op==261) return s<1.0 ? min(1.0,d/(1.0-s)) : 1.0;
    if(op==262) return s>0.0 ? max(0.0,1.0-(1.0-d)/s) : 0.0;
    if(op==263) return max(d,s);
    if(op==264) return min(d,s);
    if(op==265) return abs(d-s);
    if(op==266) return d+s-2.0*d*s;
    if(op==267) return luma*s;
    return s;
}
)";
    for (unsigned i=0;i<slots;++i) s += "uniform highp sampler2D clip"+std::to_string(i)+";\n";
    s += R"(
void main() {
    vec2 screen = gl_FragCoord.xy / canvas;
    vec2 pos = clamp(uv,0.0,1.0)*tile.zw;
    vec4 texel;
    if (smoothing && compressedAtlas) {
        texel = SAMPLE(atlas, (tile.xy + pos) / atlasSize);
    } else if (smoothing) {
        // RGBA uploads retain fractional source alpha through blending.
        // Clamp taps only at the outer edge of the atlas.
        vec2 at = clamp(tile.xy + pos - 0.5, vec2(0.0), atlasSize - 1.0);
        vec2 lo = floor(at), f = at - lo;
        vec2 hi = min(lo + 1.0, atlasSize - 1.0);
        lo = (lo + 0.5) / atlasSize;
        hi = (hi + 0.5) / atlasSize;
        texel = mix(mix(SAMPLE(atlas, lo), SAMPLE(atlas, vec2(hi.x, lo.y)), f.x),
                    mix(SAMPLE(atlas, vec2(lo.x, hi.y)), SAMPLE(atlas, hi), f.x), f.y);
    } else {
        vec2 center=min(floor(pos),tile.zw-1.0)+0.5;
        texel=SAMPLE(atlas,(tile.xy+center)/atlasSize);
    }
    float coverage = opacity;
)";
    for (unsigned i=0;i<slots;++i) {
        const auto id=std::to_string(i);
        s += "    if(clipCount>"+id+") coverage *= SAMPLE(clip"+id+",screen).r;\n";
    }
    if (pls) s += "    vec4 d=pixelLocalLoadANGLE(dst);\n";
    else if (fetch) s += "    vec4 d=gl_LastFragData[0];\n";
    else s += "    vec4 d=SAMPLE(backdrop,screen);\n";
    s += R"(
    float sa=clamp(texel.a*MATERIAL_GAIN.a*coverage,0.0,1.0);
    vec4 result=d;
    if(maskDraw) {
        result=vec4(d.r+(1.0-d.r)*sa,0.0,0.0,0.0);
    } else if (op == 268 || op == 269) {
        if (sa > 0.0) {
            vec3 center = destinationColor(gl_FragCoord.xy);
            result = vec4(mix(center, spatialColor(gl_FragCoord.xy, center), sa), d.a);
        }
    } else if(sa>0.0) {
        vec3 coeff=vec3(0.298912,0.586611,0.114478);
        vec3 s=min(vec3(1.0),mix(texel.rgb,vec3(dot(texel.rgb,coeff)),gray)*MATERIAL_GAIN.rgb);
        float alpha=sa+d.a*(1.0-sa);
        if(op==1) result=vec4(d.rgb+s*sa,d.a);
        else if(op==2) result=vec4(d.rgb-s*sa,d.a);
        else if(op==0) {
            vec3 effective=(1.0-d.a)*s+d.a*s;
            result=vec4((sa*effective+d.a*(1.0-sa)*d.rgb)/alpha,alpha);
#ifdef VERTEX_COLOR
            if (d.a == 0.0) result.rgb = s;
#endif
        } else {
            float luma=dot(d.rgb,coeff);
            vec3 blended=vec3(channel(d.r,s.r,luma),channel(d.g,s.g,luma),channel(d.b,s.b,luma));
            result=vec4(mix(d.rgb,blended,sa),d.a);
        }
    }
    result=floor(clamp(result,0.0,1.0)*255.0+0.5)/255.0;
)";
    s += pls ? "    pixelLocalStoreANGLE(dst,result);\n}\n" : "    gl_FragColor=result;\n}\n";
    return s;
}
