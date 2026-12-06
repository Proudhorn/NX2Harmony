#version 460
layout(location = 0) flat in uint v_value;
layout(location = 0) out uint o_value;
void main() { o_value = v_value; }
