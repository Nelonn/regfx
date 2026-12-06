struct VSInput {
  float2 a_pos : TEXCOORD0;
};

[[vk::binding(0, 0)]] cbuffer VertexUBO : register(b0) {
  float4 u_pos_xform; // clip = a_pos * xy + zw
  float4 u_tex_xform; // coord = a_pos * xy + zw
};

struct VSOutput {
  float4 position : SV_Position;
  float2 coord : TEXCOORD0;
};

VSOutput main(VSInput input) {
  VSOutput output;
  output.position = float4(input.a_pos * u_pos_xform.xy + u_pos_xform.zw, 0.0, 1.0);
  output.coord = input.a_pos * u_tex_xform.xy + u_tex_xform.zw;
  return output;
}
