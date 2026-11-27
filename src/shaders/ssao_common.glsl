// Integer depth fetches: with supersampling a window pixel center falls between two depth texels, and nearest sampling
// picks either one every other column (stripes on grazing surfaces).
float depthAt(ivec2 c) {
  ivec2 size = textureSize(depth, 0);
  return texelFetch(depth, clamp(c, ivec2(0), size - 1), 0).r;
}
