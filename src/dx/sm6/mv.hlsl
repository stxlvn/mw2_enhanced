// target: cs_6_2
// The camera's motion vectors with the moving objects' (src/dx/natfsr3.c mv_cs: the same computation and the same root signature), for shader model 6.2: DXC builds it
// (tools/gen_sm6.py -> src/dx/sm6_gen.h, -enable-16bit-types) and natfsr3.c loads it when the GPU has shader model 6.2 and native 16-bit operations (MW2COOP_NOSM6=1: shader model 5).
// In render pixels, from the current pixel to where the same surface point was in the previous frame, without any jitter.
cbuffer C : register(b0)
{
	float4 T0;
	float4 T1;
	float4 T2;
	float4 T3;
	float4 P; // the depth mapping (P.x, P.y), this frame's jitter (P.z, P.w)
	float4 Q; // the scale (Q.x); the view's corner in the moving objects' image (Q.y, Q.z); Q.w > 0.5: that image holds this frame's objects
};
Texture2D<float> depth : register(t0);
Texture2D<float2> obj : register(t1);
RWTexture2D<float2> mv : register(u0);

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	depth.GetDimensions(w, h);
	if (id.x >= w || id.y >= h)
		return;
	const float z = (depth.Load(int3(id.xy, 0)) - P.x) * P.y;
	float2 ndc = float2((id.x + 0.5) / w * 2.0 - 1.0, 1.0 - (id.y + 0.5) / h * 2.0);
	ndc.x -= 2.0 * P.z / w;
	ndc.y += 2.0 * P.w / h;
	const float4 v = float4(ndc, z, 1.0);
	const float4 pc = v.x * T0 + v.y * T1 + v.z * T2 + v.w * T3; // (in 32 bits: the matrices take the world's distances)
	float2 r = float2(0.0, 0.0);
	if (pc.w > 1e-6 && z > 0.0) {
		const float2 pn = pc.xy / pc.w;
		r = float2((pn.x - ndc.x) * 0.5 * w, -(pn.y - ndc.y) * 0.5 * h);
	}
	if (Q.w > 0.5) {
		const float2 o = obj.Load(int3(int2(id.xy) + int2(Q.yz), 0));
		if (o.x < 30000.0)
			r = o;
	}
	// the image is 16-bit floats: the vector is rounded to them in 16-bit arithmetic (what the store would do), the first use of the native 16-bit types
	const float16_t2 r16 = (float16_t2)(r * Q.x);
	mv[id.xy] = float2(r16);
}
