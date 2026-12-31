#version 330 core

in vec4 vColor;
out vec4 FragColor;

void main() {
    // Premultiplied alpha output for GL_ONE, GL_ONE_MINUS_SRC_ALPHA
    FragColor = vec4(vColor.rgb * vColor.a, vColor.a);
}
