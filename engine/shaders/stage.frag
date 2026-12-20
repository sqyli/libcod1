#version 450
// one material stage, as the fixed-function pipeline ran it: texture 0 times the stage color
// (rgbGen/alphaGen), textures 1 and 2 combined in (modulate, add, decal or a texEnvCombine
// equation, clamped per unit like GL), then the alpha test. Built twice: -DNO_DISCARD for stages
// with no alpha test (a shader that can discard loses early depth testing on Intel)
layout(set = 2, binding = 0) uniform sampler2D tex0;
layout(set = 2, binding = 1) uniform sampler2D tex1;
layout(set = 2, binding = 2) uniform sampler2DArray lightmaps; // the map's pages (stage.vert)
layout(set = 2, binding = 3) uniform sampler2DArray textures; // a material group's images (stage.vert)
layout(set = 2, binding = 4) uniform sampler2D tex2;
layout(set = 3, binding = 0) uniform Stage {
	vec4 color;
	ivec4 mode; // x: rgb (0 color, 1 vertex * color, 2 (1 - vertex) * color), y: alpha (same),
		    // z: alpha test (1 > 0, 2 < 0.5, 3 >= 0.5), w: bundles | combine1 << 4 | combine2 << 8
	vec4 fog_color; // w unused
	vec4 fog;	// x: 0 none, 1 linear, 2 exp; y start, z end, w density
	ivec4 env;	// texEnvCombine: bundle 1's rgb, alpha, bundle 2's (r_shader.h)
	vec4 env_const[2]; // their constant colors
};
layout(location = 0) in vec2 uv0;
layout(location = 1) in vec2 uv1;
layout(location = 2) in vec4 vcolor;
layout(location = 3) in vec2 fogc;
layout(location = 5) flat in float layer0;
layout(location = 6) flat in float layer1;
layout(location = 7) flat in float tex_layer;
layout(location = 8) in vec2 uv2;
layout(location = 9) flat in float layer2;
layout(location = 0) out vec4 frag;

// a texEnvCombine source: previous, texture, fragment or constant color, its alpha, one minus it
vec4 env_src(int a, vec4 p, vec4 t, vec4 f, vec4 k)
{
	vec4 v = (a & 3) == 0 ? p : (a & 3) == 1 ? t : (a & 3) == 2 ? f : k;
	v = (a & 4) != 0 ? vec4(v.a) : v;
	return (a & 8) != 0 ? 1.0 - v : v;
}

// one equation, times its scale (GL_RGB_SCALE / GL_ALPHA_SCALE: 1, 2, 4), clamped like a texture unit
vec4 env_eq(int e, vec4 p, vec4 t, vec4 f, vec4 k)
{
	int fn = e & 15;
	vec4 a = env_src((e >> 4) & 31, p, t, f, k), b = env_src((e >> 9) & 31, p, t, f, k), c = env_src((e >> 14) & 31, p, t, f, k);
	vec4 r = fn == 0 ? a : fn == 1 ? a * b : fn == 2 ? a + b : fn == 3 ? a + b - 0.5 : fn == 4 ? mix(b, a, c) : fn == 5 ? a - b
	       : vec4(4.0 * dot(a.rgb - 0.5, b.rgb - 0.5)); // dot3_rgb(a): into every channel
	return clamp(r * float(1 << ((e >> 19) & 3)), 0.0, 1.0);
}

// a later bundle's texel t joins the color so far
vec4 combine(int how, int rgb_eq, int alpha_eq, vec4 c, vec4 t, vec4 f, vec4 k)
{
	if (how == 0)
		return c * t;
	if (how == 1)
		return vec4(c.rgb + t.rgb, c.a * t.a);
	if (how == 2)
		return vec4(mix(c.rgb, t.rgb, t.a), c.a);
	vec4 rgb = env_eq(rgb_eq, c, t, f, k);
	return vec4(rgb.rgb, (rgb_eq & 15) == 7 ? rgb.a : env_eq(alpha_eq, c, t, f, k).a); // dot3_rgba: the alpha too
}

void main()
{
	vec3 rgb = mode.x == 1 ? vcolor.rgb * color.rgb : mode.x == 2 ? (1.0 - vcolor.rgb) * color.rgb : color.rgb;
	float a = mode.y == 1 ? vcolor.a : mode.y == 2 ? 1.0 - vcolor.a : color.a;
	vec4 f = vec4(rgb, a);
	vec4 c = (tex_layer >= 0.0 ? texture(textures, vec3(uv0, tex_layer))
		  : layer0 >= 0.0  ? texture(lightmaps, vec3(uv0, layer0))
				   : texture(tex0, uv0)) * f;
	if ((mode.w & 15) > 1) {
		vec4 t = layer1 >= 0.0 ? texture(lightmaps, vec3(uv1, layer1)) : texture(tex1, uv1);
		c = combine((mode.w >> 4) & 15, env.x, env.y, c, t, f, env_const[0]);
	}
	if ((mode.w & 15) > 2) {
		vec4 t = layer2 >= 0.0 ? texture(lightmaps, vec3(uv2, layer2)) : texture(tex2, uv2);
		c = combine((mode.w >> 8) & 15, env.z, env.w, c, t, f, env_const[1]);
	}
#ifndef NO_DISCARD
	if ((mode.z == 1 && c.a <= 0.0) || (mode.z == 2 && c.a >= 0.5) || (mode.z == 3 && c.a < 0.5))
		discard;
#endif
	if (fog.x == 1.0)
		c.rgb = mix(fog_color.rgb, c.rgb, clamp((fog.z - fogc.x) / (fog.z - fog.y), 0.0, 1.0));
	else if (fog.x == 2.0)
		c.rgb = mix(fog_color.rgb, c.rgb, exp(-fog.w * fogc.x));
	frag = c;
}
