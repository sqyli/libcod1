#version 450
// one material stage: BSP draw verts are world space (Z up). Per bundle: texture coordinates from
// tcGen, then the stage's tcMods as an affine before and after the one turb (the only per-vertex
// one), composed on the CPU. A lightmapped vertex carries its lightmap page in lm_uv.x (+ 2 * page):
// a bundle sampling the lightmap array (mode.z 1) gets that page, the others -1
layout(location = 0) in vec3 pos;
layout(location = 1) in vec2 uv;
layout(location = 2) in vec2 lm_uv;
layout(location = 3) in vec3 normal;
layout(location = 4) in vec4 color;

struct Bundle {
	ivec4 mode; // x: tcGen (0 texture, 1 lightmap, 2 environment, 3 vector), y: turb, z: 1 the lightmap array, 2 the group's texture array
	vec4 pre_s, pre_t, turb, post_s, post_t, vec_s, vec_t;
};
layout(set = 1, binding = 0) uniform View { mat4 view_proj; vec4 view_origin; vec4 view_forward; };
layout(set = 1, binding = 1) uniform Stage { Bundle b[3]; };

layout(location = 0) out vec2 o_uv0;
layout(location = 1) out vec2 o_uv1;
layout(location = 2) out vec4 o_color;
layout(location = 3) out vec2 o_fog; // radial distance (per vertex, like GL's fog coordinate), eye depth
layout(location = 4) out vec3 o_pos; // for dlight.frag
layout(location = 5) flat out float o_layer0; // the lightmap array page each bundle samples, -1: its own texture
layout(location = 6) flat out float o_layer1;
layout(location = 7) flat out float o_tex_layer; // bundle 0's layer in its material group's texture array, -1 none
layout(location = 8) out vec2 o_uv2; // a third bundle (texEnvCombine stages)
layout(location = 9) flat out float o_layer2;
#ifdef DLIGHT // built again as dlight.vert: the axes dlight.frag projects the lights on
layout(location = 5) in vec3 tangent;
layout(location = 10) out vec3 o_tangent;
layout(location = 11) out vec3 o_binormal; // N x T, normalized (0x515680)
layout(location = 12) out vec3 o_normal;
#endif

// lm_uv.x carries the lightmap page (+ 2 * page), lm_uv.y the texture array layer (+ 2 * (layer + 1))
float page = floor((lm_uv.x + 0.5) * 0.5), tex_slot = floor((lm_uv.y + 0.5) * 0.5);
vec2 lm = vec2(lm_uv.x - page * 2.0, lm_uv.y - tex_slot * 2.0);

vec2 texcoord(Bundle d)
{
	vec2 st;
	if (d.mode.x == 0)
		st = uv;
	else if (d.mode.x == 1)
		st = lm;
	else if (d.mode.x == 2) { // Q3's environment map
		vec3 viewer = normalize(view_origin.xyz - pos);
		vec3 r = normal * 2.0 * dot(normal, viewer) - viewer;
		st = vec2(0.5 + r.y * 0.5, 0.5 - r.z * 0.5);
	} else
		st = vec2(dot(pos, d.vec_s.xyz), dot(pos, d.vec_t.xyz));
	st = vec2(dot(d.pre_s.xyz, vec3(st, 1.0)), dot(d.pre_t.xyz, vec3(st, 1.0)));
	if (d.mode.y != 0) {
		st.x += sin(((pos.x + pos.z) * (1.0 / 128.0) * 0.125 + d.turb.y) * 6.28318530718) * d.turb.x;
		st.y += sin((pos.y * (1.0 / 128.0) * 0.125 + d.turb.y) * 6.28318530718) * d.turb.x;
	}
	return vec2(dot(d.post_s.xyz, vec3(st, 1.0)), dot(d.post_t.xyz, vec3(st, 1.0)));
}

void main()
{
	gl_Position = view_proj * vec4(pos, 1.0);
	if (b[0].mode.w != 0) // polygonOffset: reversed Z (depth = near / distance), 1/4096 nearer: decals and blend
		gl_Position.z *= 1.0 + 1.0 / 4096.0; // layers over their surface at any distance, never through a wall
	o_uv0 = texcoord(b[0]);
	o_uv1 = texcoord(b[1]);
	o_uv2 = texcoord(b[2]);
	o_color = color;
	o_fog = vec2(distance(pos, view_origin.xyz), dot(pos - view_origin.xyz, view_forward.xyz));
	o_pos = pos;
	o_layer0 = b[0].mode.z == 1 ? page : -1.0;
	o_layer1 = b[1].mode.z == 1 ? page : -1.0;
	o_layer2 = b[2].mode.z == 1 ? page : -1.0;
	o_tex_layer = b[0].mode.z == 2 ? tex_slot - 1.0 : -1.0;
#ifdef DLIGHT
	vec3 bn = cross(normal, tangent);
	o_tangent = tangent;
	o_binormal = dot(bn, bn) > 0.0 ? normalize(bn) : bn;
	o_normal = normal;
#endif
}
