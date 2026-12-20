#version 450
// dynamic lights on a surface (r_main.c draw_dlights): each light's blob (the dlight image) projected
// onto the vertex's tangent and binormal (quality.x 1: r_dlightQuality) or x and y, s and t across
// its radius around it, its color faded over the second half of the radius along the normal or z
// (ProjectDlightTexture 0x4ff690). Either the surface's diffuse stage with the
// blob for its lightmap, or (mode.z 1) the blob alone for "dlightshader"
layout(set = 2, binding = 0) uniform sampler2D tex0;
layout(set = 2, binding = 1) uniform sampler2D blob;
layout(set = 3, binding = 0) uniform Dlights {
	vec4 color;
	ivec4 mode; // x: rgb from the lights, else color; y: alpha test (as stage.frag's z); z: 1 dlightshader; w: lights
	vec4 fog_color;
	vec4 fog;
	ivec4 quality; // x: 1 the tangent space (r_dlightQuality 1), 0 world x, y, z
	vec4 lights[64]; // per light: origin, radius; color
};
layout(location = 0) in vec2 uv0;
layout(location = 3) in vec2 fogc;
layout(location = 4) in vec3 pos;
layout(location = 10) in vec3 tangent;
layout(location = 11) in vec3 binormal;
layout(location = 12) in vec3 normal;
layout(location = 0) out vec4 frag;

void main()
{
	vec3 sum = vec3(0.0);
	for (int i = 0; i < mode.w; i++) {
		vec4 l = lights[i * 2];
		vec3 d = l.xyz - pos;
		if (quality.x == 1)
			d = vec3(dot(d, tangent), dot(d, binormal), dot(d, normal));
		float z = abs(d.z), fade = z > l.w ? 0.0 : z >= l.w * 0.5 ? 2.0 * (l.w - z) / l.w : 1.0;
		vec3 c = mode.x == 1 || mode.z == 1 ? lights[i * 2 + 1].rgb * fade : color.rgb;
		sum += texture(blob, d.xy / l.w + 0.5).rgb * c;
	}
	if (mode.z == 1) {
		frag = vec4(sum, 1.0);
		return;
	}
	vec4 c = texture(tex0, uv0) * vec4(sum, color.a);
	if ((mode.y == 1 && c.a <= 0.0) || (mode.y == 2 && c.a >= 0.5) || (mode.y == 3 && c.a < 0.5))
		discard;
	if (fog.x == 1.0)
		c.rgb *= clamp((fog.z - fogc.x) / (fog.z - fog.y), 0.0, 1.0);
	else if (fog.x == 2.0)
		c.rgb *= exp(-fog.w * fogc.x);
	frag = c;
}
