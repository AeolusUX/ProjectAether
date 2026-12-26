#version 450
// Vertex transform and lighting adapted from Project Aether.
layout(set=0,binding=0,std430) readonly buffer Parameters { vec4 parameters[]; };
vec4 Pk(int k) { return parameters[k]; }
layout(location=0) in vec3 a_pos; layout(location=1) in vec3 a_nrm; layout(location=2) in vec2 a_uv;
layout(location=3) in vec4 a_col; layout(location=4) in uvec4 a_w0; layout(location=5) in uvec4 a_w1;
layout(location=6) in float a_id;
layout(set=1,binding=0,std140) uniform Screen { vec4 screen; };
#define u_scr screen.xy
layout(location=0) out vec3 v_uvq;
layout(location=1) noperspective out vec4 v_c0;
layout(location=2) noperspective out vec4 v_c1;
layout(location=3) noperspective out float v_fog;
int g_base;
vec4 P(int i) { return Pk(g_base + i); }
float lpow(float v, float e) { return e <= 0.0 ? 1.0 : (v > 0.0 ? pow(v, e) : v); }
vec3 safe_norm(vec3 v) { float l = length(v); return l > 0.0 ? v / l : vec3(0.0, 0.0, 1.0); }
void main() {
  g_base = int(a_id + 0.5);
  vec4 f8 = P(8), f11 = P(11), f12 = P(12), f13 = P(13);
  vec3 pos = a_pos, nrm = f11.w > 0.5 ? a_nrm : f12.xyz;
  int nb = int(f8.w + 0.5);
  if (nb > 0) {
    vec4 s0 = vec4(0.0), s1 = vec4(0.0), s2 = vec4(0.0); int bo = int(f13.w + 0.5);
    for (int j = 0; j < 8; j++) {
      if (j >= nb) break;
      float w = float(j < 4 ? a_w0[j] : a_w1[j - 4]) * (1.0 / 32768.0);
      if (w != 0.0) { s0 += w * P(bo + 3 * j); s1 += w * P(bo + 1 + 3 * j); s2 += w * P(bo + 2 + 3 * j); }
    }
    vec4 p4 = vec4(pos, 1.0), n4 = vec4(nrm, 0.0);
    pos = vec3(dot(p4, s0), dot(p4, s1), dot(p4, s2));
    nrm = vec3(dot(n4, s0), dot(n4, s1), dot(n4, s2));
  }
  if (f12.w > 0.5) nrm = -nrm;
  vec4 mp = vec4(pos, 1.0);
  vec4 w0 = P(0), w1 = P(1), w2 = P(2);
  vec3 wp = vec3(dot(mp, w0), dot(mp, w1), dot(mp, w2));
  vec4 wp4 = vec4(wp, 1.0);
  vec4 clip = vec4(dot(wp4, P(3)), dot(wp4, P(4)), dot(wp4, P(5)), dot(wp4, P(6)));
  vec4 f7 = P(7);
  float w = clip.w;
  gl_Position = vec4((clip.x * f7.x + f8.x * w) * u_scr.x - w, w - (clip.y * f7.y + f8.y * w) * u_scr.y,
                     (clip.z * f7.z + f8.z * w) * (1.0 / 65535.0), w);
  vec4 f9 = P(9);
  vec2 uv = f11.z > 0.5 ? a_uv * f9.xy + f9.zw : f11.xy;
  vec4 col = f13.x > 0.5 ? a_col : P(14);
  vec4 c0 = col; vec3 c1 = vec3(0.0);
  if (f13.y > 0.5) {
    vec3 n4w = vec3(dot(vec4(nrm, 0.0), w0), dot(vec4(nrm, 0.0), w1), dot(vec4(nrm, 0.0), w2));
    vec3 wn = safe_norm(n4w);
    vec4 f20 = P(20), f21 = P(21);
    vec4 mac = f20.y > 0.5 ? col : P(15), mdc = f20.z > 0.5 ? col : P(16), msc = f20.w > 0.5 ? col : P(17);
    vec4 fin = P(19) + mac * P(18);
    vec3 spec = vec3(0.0);
    for (int li = 0; li < 4; li++) {
      int b = 22 + 8 * li;
      vec4 k = P(b + 6);
      if (k.x < 0.5) continue;
      vec3 L = P(b).xyz; float att = 1.0;
      if (k.y < 0.5) {
        L -= wp; float d = length(L); L = d > 0.0 ? L / d : vec3(0.0, 0.0, 1.0);
        vec3 a = P(b + 2).xyz; float at = 1.0 / (a.x + a.y * d + a.z * d * d);
        att = at > 0.0 ? min(at, 1.0) : 0.0;
      }
      if (k.z > 0.5) { vec4 ce = P(b + 7); float raw = dot(P(b + 1).xyz, L); att *= raw >= ce.x ? lpow(raw, ce.y) : 0.0; }
      fin += P(b + 3) * mac * att;
      float df = dot(L, wn);
      if (k.w > 1.5) df = lpow(df, f20.x);
      if (df > 0.0) fin += P(b + 4) * mdc * (att * df);
      if (k.w > 0.5 && k.w < 1.5 && df >= 0.0) {
        float sf = lpow(dot(safe_norm(L + vec3(0.0, 0.0, 1.0)), wn), f20.x);
        if (sf > 0.0) spec += (P(b + 5) * msc).rgb * (att * sf);
      }
    }
    c0 = clamp(fin + (f21.y > 0.5 ? vec4(spec, 0.0) : vec4(0.0)), 0.0, 1.0);
    c1 = f21.x > 0.5 ? clamp(spec, 0.0, 1.0) : vec3(0.0);
  }
  float fog = f13.z > 0.5 ? dot(mp, P(10)) : 1.0;
  v_uvq = vec3(uv, 1.0); v_c0 = c0; v_c1 = vec4(c1, 0.0); v_fog = fog;
}
