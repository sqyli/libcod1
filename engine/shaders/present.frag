#version 450
// the scene to the screen, brightened like the original's overbright gamma ramp: the 8-bit
// framebuffer (already clamped) times 2^r_overBrightBits, clamped again; alpha scale.y (the
// shell shock's saved screen drawn over the scene)
layout(set = 2, binding = 0) uniform sampler2D scene;
layout(set = 3, binding = 0) uniform Present { vec4 scale; };
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 frag;

void main()
{
	frag = vec4(min(texture(scene, uv).rgb * scale.x, 1.0), scale.y);
}
