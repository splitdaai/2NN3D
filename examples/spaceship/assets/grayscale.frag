in vec2 v_uv;
uniform sampler2D u_scene;
out vec4 f_color;
void main() {
    vec4 scene = texture(u_scene, v_uv);
    float luminance = dot(scene.rgb, vec3(0.2126, 0.7152, 0.0722));
    f_color = vec4(vec3(luminance), scene.a);
}
