// How strong a classic region's detail layer shows (the region draw's TEXTUREFACTOR alpha, 0x10018e2e), 0 to 1:
// d = how far the camera is outside the batch's box (`lo`, `hi` in x and y) along x plus along y; drawn while
// d < min(600, FogEnd x 1.414), alpha min(160, round((1 - d / 600) x 255)). render/detail_reach.h has the same reach.
float detail_fade(vec2 lo, vec2 hi, vec2 eye, float fog_end) {
    float d = max(lo.x - eye.x, 0.0) + max(eye.x - hi.x, 0.0) + max(lo.y - eye.y, 0.0) + max(eye.y - hi.y, 0.0);
    float factor = d < min(600.0, fog_end * 1.414) ? min(160.0, roundEven((1.0 - d * 0.0016666667) * 255.0)) : 0.0;
    return factor / 255.0;
}
