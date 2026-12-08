// Injected into runWorker({ glLuma: GlLuma.create }) by the bench and demo workers; not part of the library
// bundle (measured slower than the VideoFrame and bitmap paths, docs/03).
// WebGL2 luma readback for the worker (docs/03 "Path 3"). Draws an ImageBitmap/VideoFrame into an RGBA8
// render target of (w/4) x h where each texel packs 4 neighbouring luma pixels, Y = (77R + 150G + 29B) / 256.
// readPixels(RGBA) then returns tightly packed Y8, 1 byte per pixel, written straight into the engine frame
// buffer at its row stride (PACK_ROW_LENGTH). Downscaling (source → processing size) happens in the shader
// with bilinear sampling, so the readback is at the processing size, never full-res RGBA.

const VS = `#version 300 es
in vec2 p;
void main() { gl_Position = vec4(p, 0.0, 1.0); }`;

// Output texel (x, y) covers luma pixels 4x..4x+3 of row y; row 0 is the image top (readPixels returns
// GL row 0 first, so no flip is needed).
const FS = `#version 300 es
precision highp float;
uniform sampler2D t;
uniform vec2 inv;   // 1 / (dst width, dst height) in luma pixels
out vec4 o;
float l(float x) {
  vec3 c = texture(t, vec2((x + 0.5) * inv.x, gl_FragCoord.y * inv.y)).rgb;
  return dot(c, vec3(77.0, 150.0, 29.0) / 256.0);
}
void main() {
  float x = floor(gl_FragCoord.x) * 4.0;
  o = vec4(l(x), l(x + 1.0), l(x + 2.0), l(x + 3.0));
}`;

export class GlLuma {
  private readonly gl: WebGL2RenderingContext;
  private readonly tex: WebGLTexture;
  private readonly rt: WebGLTexture;
  private readonly fbo: WebGLFramebuffer;
  private readonly uInv: WebGLUniformLocation | null;
  private rtW = 0;
  private rtH = 0;

  /** null when WebGL2 in an OffscreenCanvas is unavailable or the shaders fail. */
  static create(): GlLuma | null {
    try {
      const C = (globalThis as { OffscreenCanvas?: typeof OffscreenCanvas }).OffscreenCanvas;
      if (!C) return null;
      const gl = new C(1, 1).getContext('webgl2', { antialias: false, depth: false, stencil: false, alpha: true, preserveDrawingBuffer: false }) as WebGL2RenderingContext | null;
      return gl ? new GlLuma(gl) : null;
    } catch {
      return null;
    }
  }

  private constructor(gl: WebGL2RenderingContext) {
    this.gl = gl;
    const sh = (type: number, src: string) => {
      const s = gl.createShader(type)!;
      gl.shaderSource(s, src);
      gl.compileShader(s);
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(`GlLuma shader: ${gl.getShaderInfoLog(s)}`);
      return s;
    };
    const prog = gl.createProgram()!;
    gl.attachShader(prog, sh(gl.VERTEX_SHADER, VS));
    gl.attachShader(prog, sh(gl.FRAGMENT_SHADER, FS));
    gl.bindAttribLocation(prog, 0, 'p');
    gl.linkProgram(prog);
    if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) throw new Error(`GlLuma link: ${gl.getProgramInfoLog(prog)}`);
    gl.useProgram(prog);
    this.uInv = gl.getUniformLocation(prog, 'inv');
    gl.uniform1i(gl.getUniformLocation(prog, 't'), 0);
    const buf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, buf);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    const mk = (filter: number) => {
      const t = gl.createTexture()!;
      gl.bindTexture(gl.TEXTURE_2D, t);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, filter);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, filter);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      return t;
    };
    this.rt = mk(gl.NEAREST);
    this.tex = mk(gl.LINEAR);
    this.fbo = gl.createFramebuffer()!;
    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
    gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, false);
  }

  /**
   * Draws `src` scaled to w x h luma pixels and reads it into `dst` (row r at dst[r * stride]).
   * w is rounded up to a multiple of 4 internally; stride must be a multiple of 4 and >= that width.
   */
  read(src: TexImageSource, w: number, h: number, dst: Uint8Array, stride: number): void {
    const gl = this.gl;
    const qw = (w + 3) >> 2;
    if (stride % 4 !== 0 || stride < qw * 4) throw new Error(`GlLuma: stride ${stride} must be a multiple of 4 and >= ${qw * 4}`);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.tex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, src);
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.fbo);
    if (qw !== this.rtW || h !== this.rtH) {
      gl.bindTexture(gl.TEXTURE_2D, this.rt);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, qw, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.rt, 0);
      this.rtW = qw;
      this.rtH = h;
      gl.bindTexture(gl.TEXTURE_2D, this.tex);
    }
    gl.viewport(0, 0, qw, h);
    gl.uniform2f(this.uInv, 1 / (qw * 4), 1 / h);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    gl.pixelStorei(gl.PACK_ROW_LENGTH, stride >> 2);
    gl.readPixels(0, 0, qw, h, gl.RGBA, gl.UNSIGNED_BYTE, dst);
    gl.pixelStorei(gl.PACK_ROW_LENGTH, 0);
  }
}
