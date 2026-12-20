#version 450
// a model surface skinned and lit on the GPU: each vertex has up to four bones with its
// position in their space (xmodel v14), the normal in the first one's; the bones' poses (model
// space, quaternion + translation) are a palette in a storage buffer. Lighting is GL's fixed
// function as the original's models get it (R_LightVertex in r_light.c), per vertex.
layout(location = 0) in vec3 bp0;
layout(location = 1) in vec3 bp1;
layout(location = 2) in vec3 bp2;
layout(location = 3) in vec3 bp3;
layout(location = 4) in vec4 weight;
layout(location = 5) in uvec4 bone;
layout(location = 6) in vec3 bone_normal;
layout(location = 7) in vec2 uv;
layout(location = 8) in float layer; // its image in the surface group's texture array

struct Bundle {
	ivec4 mode; // x: tcGen (0 texture, 1 lightmap, 2 environment, 3 vector), y: turb
	vec4 pre_s, pre_t, turb, post_s, post_t, vec_s, vec_t;
};
struct Light {
	vec4 pos;     // w 0: the direction toward it
	vec4 ambient; // times the light's weight for this entity
	vec4 diffuse;
	vec4 spot;    // xyz direction, w cos(cutoff) (-2: no spot)
	vec4 att;     // constant, linear, quadratic, spot exponent
};
layout(std430, set = 0, binding = 0) readonly buffer Palette { vec4 bones[]; }; // q, t per bone
layout(set = 1, binding = 0) uniform View { mat4 view_proj; vec4 view_origin; vec4 view_forward; };
layout(set = 1, binding = 1) uniform Stage { Bundle b[3]; };
struct Entity {
	vec4 origin;  // w: the palette's first bone
	vec4 axis[3]; // scaled
	vec4 ambient; // w: number of lights, -1 fullbright (xyz its color)
	Light lights[8];
};
// one draw is every instance of a surface: instance i is entity inst[first.x + i]
layout(std430, set = 0, binding = 1) readonly buffer Entities { Entity ents[]; };
layout(std430, set = 0, binding = 2) readonly buffer Instances { int inst[]; };
layout(set = 1, binding = 2) uniform Draw { ivec4 first; };
Entity E;

layout(location = 0) out vec2 o_uv0;
layout(location = 1) out vec2 o_uv1;
layout(location = 2) out vec4 o_color;
layout(location = 3) out vec2 o_fog;
layout(location = 5) flat out float o_layer0; // no lightmaps (stage.frag)
layout(location = 6) flat out float o_layer1;
layout(location = 7) flat out float o_tex_layer;
layout(location = 8) out vec2 o_uv2;
layout(location = 9) flat out float o_layer2;

vec3 rotate(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

vec3 pos, normal;

vec2 texcoord(Bundle d)
{
	vec2 st;
	if (d.mode.x == 2) { // Q3's environment map
		vec3 viewer = normalize(view_origin.xyz - pos);
		vec3 r = normal * 2.0 * dot(normal, viewer) - viewer;
		st = vec2(0.5 + r.y * 0.5, 0.5 - r.z * 0.5);
	} else if (d.mode.x == 3)
		st = vec2(dot(pos, d.vec_s.xyz), dot(pos, d.vec_t.xyz));
	else
		st = uv;
	st = vec2(dot(d.pre_s.xyz, vec3(st, 1.0)), dot(d.pre_t.xyz, vec3(st, 1.0)));
	if (d.mode.y != 0) {
		st.x += sin(((pos.x + pos.z) * (1.0 / 128.0) * 0.125 + d.turb.y) * 6.28318530718) * d.turb.x;
		st.y += sin((pos.y * (1.0 / 128.0) * 0.125 + d.turb.y) * 6.28318530718) * d.turb.x;
	}
	return vec2(dot(d.post_s.xyz, vec3(st, 1.0)), dot(d.post_t.xyz, vec3(st, 1.0)));
}

vec3 light(vec3 p, vec3 n)
{
	int num = int(E.ambient.w);
	if (num < 0)
		return E.ambient.xyz;
	vec3 c = E.ambient.xyz;
	for (int i = 0; i < num; i++) {
		vec3 L;
		float att = 1.0;
		if (E.lights[i].pos.w == 0.0)
			L = E.lights[i].pos.xyz;
		else {
			L = E.lights[i].pos.xyz - p;
			float d = length(L);
			float a = E.lights[i].att.x + E.lights[i].att.y * d + E.lights[i].att.z * d * d;
			att = a > 0.0 ? 1.0 / a : 0.0;
		}
		float len = length(L);
		if (len > 0.0)
			L /= len;
		if (E.lights[i].spot.w > -2.0) {
			float sl = length(E.lights[i].spot.xyz);
			float d = sl > 0.0 ? -dot(L, E.lights[i].spot.xyz) / sl : 0.0;
			att *= d < E.lights[i].spot.w ? 0.0 : pow(max(d, 0.0), E.lights[i].att.w);
		}
		c += att * (E.lights[i].ambient.xyz + max(dot(n, L), 0.0) * E.lights[i].diffuse.xyz);
	}
	return clamp(c, 0.0, 1.0);
}

void main()
{
	E = ents[inst[first.x + gl_InstanceIndex]];
	int base = int(E.origin.w) * 2;
	vec3 m = vec3(0.0);
	m += weight.x * (rotate(bones[base + int(bone.x) * 2], bp0) + bones[base + int(bone.x) * 2 + 1].xyz);
	m += weight.y * (rotate(bones[base + int(bone.y) * 2], bp1) + bones[base + int(bone.y) * 2 + 1].xyz);
	m += weight.z * (rotate(bones[base + int(bone.z) * 2], bp2) + bones[base + int(bone.z) * 2 + 1].xyz);
	m += weight.w * (rotate(bones[base + int(bone.w) * 2], bp3) + bones[base + int(bone.w) * 2 + 1].xyz);
	vec3 mn = rotate(bones[base + int(bone.x) * 2], bone_normal);
	pos = E.origin.xyz + E.axis[0].xyz * m.x + E.axis[1].xyz * m.y + E.axis[2].xyz * m.z;
	normal = normalize(E.axis[0].xyz * mn.x + E.axis[1].xyz * mn.y + E.axis[2].xyz * mn.z);
	gl_Position = view_proj * vec4(pos, 1.0);
	if (b[0].mode.w != 0) // polygonOffset: reversed Z (depth = near / distance), 1/4096 nearer: decals and blend
		gl_Position.z *= 1.0 + 1.0 / 4096.0; // layers over their surface at any distance, never through a wall
	o_uv0 = texcoord(b[0]);
	o_uv1 = texcoord(b[1]);
	o_uv2 = texcoord(b[2]);
	o_color = vec4(light(pos, normal), 1.0);
	o_fog = vec2(distance(pos, view_origin.xyz), dot(pos - view_origin.xyz, view_forward.xyz));
	o_layer0 = -1.0;
	o_layer1 = -1.0;
	o_layer2 = -1.0;
	o_tex_layer = b[0].mode.z == 2 ? layer : -1.0;
}
