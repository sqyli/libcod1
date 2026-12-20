#version 450
// a waterMap stage, as the original's NV texture shader + register combiner path (the 4-unit card):
// the wave normal map expanded to [-1, 1] (world space: the stage's tcGen vector is planar in
// world x, y), the water's color from the first cube map along it, the reflection from the second
// along the eye vector reflected about it (dot_product_reflect_cube_map_eye: 2 N (N.E) / (N.N) - E),
// mixed by the reflection's alpha, times the stage color; alpha the reflection's or the color's
layout(set = 2, binding = 0) uniform sampler2D waves;
layout(set = 2, binding = 1) uniform samplerCube water_color;
layout(set = 2, binding = 2) uniform samplerCube reflection;
layout(set = 3, binding = 0) uniform Water {
	vec4 color;
	ivec4 mode; // x: rgb (0 color, 1 vertex * color, 2 (1 - vertex) * color), y: alpha (same), w: 1 alpha from the reflection
	vec4 fog_color; // w unused
	vec4 fog;	// x: 0 none, 1 linear, 2 exp; y start, z end, w density
	ivec4 env;	// stage.frag's texEnvCombine (unused)
	vec4 env_const[2];
	vec4 eye;
};
layout(location = 0) in vec2 uv0;
layout(location = 2) in vec4 vcolor;
layout(location = 3) in vec2 fogc;
layout(location = 4) in vec3 pos;
layout(location = 0) out vec4 frag;

void main()
{
	vec3 rgb = mode.x == 1 ? vcolor.rgb * color.rgb : mode.x == 2 ? (1.0 - vcolor.rgb) * color.rgb : color.rgb;
	float a = mode.y == 1 ? vcolor.a : mode.y == 2 ? 1.0 - vcolor.a : color.a;
	vec3 n = texture(waves, uv0).rgb * 2.0 - 1.0, e = eye.xyz - pos;
	vec3 r = 2.0 * n * dot(n, e) / max(dot(n, n), 1e-6) - e;
	vec4 refl = texture(reflection, r);
	vec4 c = vec4(mix(texture(water_color, n).rgb, refl.rgb, refl.a) * rgb, mode.w == 1 ? refl.a : a);
	if (fog.x == 1.0)
		c.rgb = mix(fog_color.rgb, c.rgb, clamp((fog.z - fogc.x) / (fog.z - fog.y), 0.0, 1.0));
	else if (fog.x == 2.0)
		c.rgb = mix(fog_color.rgb, c.rgb, exp(-fog.w * fogc.x));
	frag = c;
}
