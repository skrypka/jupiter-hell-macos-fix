#version 430
// Representative test shader: exercises every transform the shim applies to
// the real Jupiter Hell 1.9 shaders (this mirrors their structure).
#extension GL_KHR_vulkan_glsl : enable

struct shader_data
{
	mat4  model;
	vec4  color;
	ivec4 boffset;
	vec4  ecolor;
};

layout(std140, binding = 11 ) uniform nv_common_block_01
{
	mat4 m_view;
	mat4 m_view_inv;
};

layout(binding = 1) uniform sampler2D nv_t_diffuse;

#ifdef VK
layout(std140, binding = 0) readonly buffer shader_data_block
{
	shader_data sdata[];
};
#else
layout(std140, binding = 0) buffer shader_data_block
{
	shader_data sdata[];
};
#endif

layout(location = 0) in vec3 nv_position;
layout(location = 7) in uint nv_draw_id;
layout(location = 0) out flat float light_index;
out vec4 v_color;

vec3 linearize3( vec3 x )
{
	return pow( x, vec3(2.2) );
}

vec3 dark_saturation( vec3 rgb, float adjustment )
{
	const vec3 w   = linearize3( vec3( 0.2125, 0.7154, 0.0721 ) );
	vec3 intensity = vec3( dot( rgb, w ) ) * 0.6;
	return mix( intensity, rgb, adjustment );
}

void main()
{
	mat4 model = sdata[nv_draw_id].model;
	v_color    = sdata[nv_draw_id].color;
	int boff   = sdata[nv_draw_id].boffset.x;
	light_index = float( boff );
	gl_Position = m_view * model * vec4( nv_position, 1.0 );
}
