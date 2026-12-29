in vec2 v_uv;
uniform sampler2D u_scene;
out vec4 f_color;
void main()
{
    f_color = texture(u_scene, v_uv).bgra;
}
