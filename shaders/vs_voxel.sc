$input a_position, a_color0, a_texcoord0, a_texcoord1
$output v_color0, v_texcoord0, v_texcoord1, v_fogdist, v_clipdist

// Minimal voxel vertex shader: transform by the model-view-projection matrix
// and pass through the per-vertex color, the tile-local atlas UV (texcoord0),
// and the bound tile's atlas sub-rect (texcoord1 = u0,v0,u1,v1). The model
// matrix carries the floating-origin (camera-local) translation set per voxel on
// the CPU side. The fragment shader wraps the in-tile UV into the sub-rect.
//
// v_fogdist is the camera-forward distance (depth) to the vertex, the input to the
// fragment shader's distance-obscurance fog (M17). It is the perspective `w` of the
// clip-space position — for bx::mtxProj, |clip.w| == the view-space depth in metres
// — which is always present (no dependence on a predefined u_modelView the bytecode
// optimizer might drop). gl_Position is computed exactly as before, so a scene with
// fog disabled is byte-identical; the distance is a separate output.

// Clip planes (Task 6, include/renderer/ClipPlane.h). u_clipPlane[i] = (n, w) in
// CAMERA-LOCAL space, n a unit normal and w = -dot(n, pointOnPlane). The model matrix
// already carries the camera-local translation, so mul(u_model[0], pos) is the vertex's
// camera-local position and dot(n,p)+w is its signed distance to plane i. The four
// distances travel to the fragment shader in one vec4 varying: a plane is linear, so
// interpolating the per-vertex distances is EXACT, and the fragment discards where it
// goes negative. A disabled plane is (0,0,0,0) -> distance 0 -> never discards, so a
// scene with no planes is unchanged.

#include <bgfx_shader.sh>

uniform vec4 u_clipPlane[4];

void main()
{
	vec3 local = mul(u_model[0], vec4(a_position, 1.0) ).xyz;
	v_clipdist = vec4(
		dot(u_clipPlane[0].xyz, local) + u_clipPlane[0].w,
		dot(u_clipPlane[1].xyz, local) + u_clipPlane[1].w,
		dot(u_clipPlane[2].xyz, local) + u_clipPlane[2].w,
		dot(u_clipPlane[3].xyz, local) + u_clipPlane[3].w);

	vec4 clip = mul(u_modelViewProj, vec4(a_position, 1.0) );
	gl_Position = clip;
	v_color0 = a_color0;
	v_texcoord0 = a_texcoord0;
	v_texcoord1 = a_texcoord1;
	v_fogdist = abs(clip.w);
}
