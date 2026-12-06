# core/frame (`frame_ops.h`)
Y8 `se::ImageView` ops, with no heap allocation (scratch comes from `Arena`). `*Scalar` / `*Simd` variants are bit-exact.
rgbaToY, downsample2x, downsampleTo, cropRotated (homography + bilinear, quad TL,TR,BR,BL to an axis-aligned rect), upsample2xBicubic (Catmull-Rom, exact 1/128 taps), computeIntegral / integralImage(Sq).
Per-call timings are in `status/A.md`.
