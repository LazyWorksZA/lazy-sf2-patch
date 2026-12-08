// HUD Clip shaders (compiled at build time by fxc, see CMakeLists.txt).

// Full-screen triangle from SV_VertexID (no vertex buffer).
float4 VsFull(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// No inputs, so it links with any vertex shader the game has bound.
float4 PsMask() : SV_Target {
    return float4(1.0, 1.0, 1.0, 1.0);
}

Texture2D<float4> g_copy : register(t0);
Texture2D<float4> g_mask : register(t1);

// Writes the saved copy back except where the glass mask is set.
float4 PsRestore(float4 pos : SV_Position) : SV_Target {
    int3 p = int3(pos.xy, 0);
    if (g_mask.Load(p).r >= 0.5) discard;
    return g_copy.Load(p);
}
