$input a_position, a_color0, a_texcoord0, a_texcoord1, i_data0, i_data1, i_data2, i_data3
$output v_color0, v_texcoord0, v_texcoord1, v_fogdist, v_clipdist

// Instanced-mesh vertex shader (roadmap Task 7, include/renderer/Instancing.h).
//
// Same outputs as vs_voxel.sc, so the EXISTING fs_voxel fragment shader is reused
// unchanged: instanced meshes get the texture atlas, distance fog and clip planes for
// free. The difference is where the model transform comes from: chunks use one model
// matrix per draw call; here each instance supplies its own, in per-instance vertex
// attributes.
//
// i_data0..2 are the rows of a 3x4 affine transform (rotation*scale in xyz, CAMERA-LOCAL
// translation in w); i_data3 is the instance's RGBA tint. Because the CPU already
// subtracted the camera position in double precision (floating origin), `local` below is
// already camera-local, which is also the space the u_viewProj matrix and the clip
// planes expect.

// NOTE for maintainers: i_data0..3 are declared in varying.def.sc (bgfx's convention maps
// them to TEXCOORD7..4). shaderc's varying-definition parser does NOT accept comments:
// a "//" line in that file silently makes every later declaration "undeclared".

#include <bgfx_shader.sh>

uniform vec4 u_clipPlane[4];

void main()
{
	vec4 p = vec4(a_position, 1.0);
	vec3 local = vec3(dot(i_data0, p), dot(i_data1, p), dot(i_data2, p));
	vec4 clip = mul(u_viewProj, vec4(local, 1.0) );
	gl_Position = clip;
	v_color0 = a_color0 * i_data3;     // vertex colour modulated by the per-instance tint
	v_texcoord0 = a_texcoord0;
	v_texcoord1 = a_texcoord1;
	v_fogdist = abs(clip.w);
	v_clipdist = vec4(
		dot(u_clipPlane[0].xyz, local) + u_clipPlane[0].w,
		dot(u_clipPlane[1].xyz, local) + u_clipPlane[1].w,
		dot(u_clipPlane[2].xyz, local) + u_clipPlane[2].w,
		dot(u_clipPlane[3].xyz, local) + u_clipPlane[3].w);
}
