<script setup>
import { onMounted, onUnmounted, ref } from "vue";
import { client } from "./client.js";
import * as handoff from "./frameHandoff.js";
import { computeFrameScale, mapPointerToFrame } from "./frameFit.js";

// Frames of a source drawn on the GPU — a scene, a plot, a picture, anything a package implements FrameSourceAPI for —
// in an area: the layer under a window (`area` — the window) or a panel (`area` — the panel, `panel`). `source` names
// the implementation. The runtime pushes a frame every tick of its loop, paced by the rate of this screen; each
// animation frame draws the newest one and says it is shown. A hidden page draws nothing and the runtime stops
// drawing for it. What lies over the frames is the panel's: its slot, with the controls it chooses.
const props = defineProps({ area: { type: String, required: true }, panel: Boolean, source: String });
const canvas = ref(null);
// Nothing to show before the first frame: the canvas stays transparent instead of black.
const shown = ref(false);

const Vertex = `#version 300 es
out vec2 uv;
void main() {
  uv = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0;
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}`;
// Rows come top first and as BGRA: flip v and swap the channels. The frame keeps its pixels around the centre of the
// box (`scale` — box over frame): a box smaller than the frame cuts both sides evenly, a larger one repeats its edges.
const Fragment = `#version 300 es
precision mediump float;
uniform sampler2D frame;
uniform vec2 scale;
uniform bool bytes; // BGRA rows loaded as RGBA; a VideoFrame comes as RGBA
uniform bool letterbox;
in vec2 uv;
out vec4 color;
void main() {
  vec2 at = 0.5 + (uv - 0.5) * scale;
  if (letterbox && (at.x < 0.0 || at.x > 1.0 || at.y < 0.0 || at.y > 1.0)) {
    color = vec4(0.06, 0.06, 0.07, 1.0);
    return;
  }
  vec4 texel = texture(frame, vec2(at.x, 1.0 - at.y));
  color = bytes ? texel.bgra : texel;
}`;

let gl = null;
let stream = null;
let observer = null;
let view = null;
let animation = 0;
let latest = null;
let size = [0, 0];
let hz = 60;
let pointed = null;
let frameSize = null; // of the frame in the texture; none before the first
let scaleAt = null;
let bytesAt = null;
let letterboxAt = null;
let contain = false;
let onScreen = null; // the frame in the texture, handed to the view that comes after this one
let place = null;    // where it was last seen on the page
let cancelMeet = () => {};

function program() {
  const compile = (type, source) => {
    const shader = gl.createShader(type);
    gl.shaderSource(shader, source);
    gl.compileShader(shader);
    return shader;
  };
  const result = gl.createProgram();
  gl.attachShader(result, compile(gl.VERTEX_SHADER, Vertex));
  gl.attachShader(result, compile(gl.FRAGMENT_SHADER, Fragment));
  gl.linkProgram(result);
  return result;
}

// The rate of the screen from the animation frames themselves: the median of the last ones.
const gaps = [];
let last = 0;
function measure(now) {
  if (last) gaps.push(now - last);
  last = now;
  if (gaps.length < 30) return;
  const sorted = [...gaps].sort((a, b) => a - b);
  gaps.length = 0;
  const measured = 1000 / sorted[sorted.length >> 1];
  if (Math.abs(measured - hz) > hz * 0.05) {
    hz = measured;
    stream?.open(...size, hz);
  }
}

function animate(now) {
  animation = view.requestAnimationFrame(animate);
  measure(now);
  if (pointed && stream) {
    stream.pointer(...pointed);
    pointed = null;
  }
  if (!latest || !stream) return;
  cancelMeet();
  upload(latest);
  latest = null;
  stream.shown();
}

// A shared frame (video) stays open while it is on screen — it may go to the next view in this place — and is closed
// when another replaces it: then its buffer goes back to the runtime.
function upload(frame) {
  const { width, height, pixels, video } = frame;
  if (video) gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, video);
  else gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
  gl.uniform1i(bytesAt, video ? 0 : 1);
  frameSize = [width, height];
  if (onScreen !== frame) onScreen?.video?.close();
  onScreen = frame;
  draw();
}

// The texture into the whole buffer, pixel for pixel: until a frame of a new size comes, the old one slides under the
// edges instead of stretching.
function draw() {
  if (!frameSize) return;
  const { width, height } = canvas.value;
  gl.viewport(0, 0, width, height);
  const [sx, sy] = computeFrameScale(width, height, frameSize[0], frameSize[1], contain);
  gl.uniform2f(scaleAt, sx, sy);
  gl.uniform1i(letterboxAt, contain ? 1 : 0);
  gl.drawArrays(gl.TRIANGLES, 0, 3);
  shown.value = true;
}

// A frame that came while another waits for the screen replaces it: that one is shown as skipped.
function receive(frame) {
  if (latest) {
    latest.video?.close();
    stream.shown();
  }
  latest = frame;
}

function move(event) {
  const bounds = canvas.value.getBoundingClientRect();
  const scale = view.devicePixelRatio || 1;
  const localX = (event.clientX - bounds.left) * scale;
  const localY = (event.clientY - bounds.top) * scale;
  if (contain && frameSize) {
    pointed = mapPointerToFrame(localX, localY, canvas.value.width, canvas.value.height, frameSize[0], frameSize[1], true);
  } else {
    pointed = [localX, localY];
  }
}

// Off the area: a source routes the cursor nowhere (a scene lets the controller go to another area).
const leave = () => (pointed = [-1, -1]);

onMounted(() => {
  view = canvas.value.ownerDocument.defaultView;
  gl = canvas.value.getContext("webgl2", { alpha: false, antialias: false, depth: false });
  const shaders = program();
  gl.useProgram(shaders);
  scaleAt = gl.getUniformLocation(shaders, "scale");
  bytesAt = gl.getUniformLocation(shaders, "bytes");
  letterboxAt = gl.getUniformLocation(shaders, "letterbox");
  gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);

  observer = new ResizeObserver(([entry]) => {
    const scale = view.devicePixelRatio || 1;
    const width = Math.round(entry.contentRect.width * scale);
    const height = Math.round(entry.contentRect.height * scale);
    // A hidden area (a tab in the background, a collapsed group) asks for no frames and holds no cursor: its view
    // must not take the controller of the scene. Its buffer and last frame stay for when it shows again.
    if (!width || !height) return hide();
    const showing = !stream;
    place = canvas.value.getBoundingClientRect();
    size = [width, height];
    // Resizing the buffer clears it: the last frame goes back at once, before the box is painted.
    [canvas.value.width, canvas.value.height] = size;
    draw();
    // Until its own first frame comes, the view shows what the view before it showed in this place.
    if (showing) cancelMeet = handoff.meet(place, view, (frame) => (latest ? frame.video?.close() : upload(frame)));
    stream ??= client.frames(props.area, receive, {
      panel: props.panel,
      source: props.source,
      onFit: (next) => {
        contain = next;
        draw();
      },
    });
    stream.open(...size, hz);
  });
  observer.observe(canvas.value);
  animation = view.requestAnimationFrame(animate);
});

function hide() {
  if (!stream) return;
  cancelMeet();
  // The frame on screen goes to the next view here; the texture keeps it for this one.
  if (onScreen && place) handoff.leave(place, view, onScreen);
  else onScreen?.video?.close();
  onScreen = null;
  latest?.video?.close();
  stream.pointer(-1, -1);
  stream.close();
  stream = null;
  latest = null;
}

onUnmounted(() => {
  view.cancelAnimationFrame(animation);
  observer.disconnect();
  hide();
  onScreen?.video?.close();
});
</script>

<template>
  <div class="overlaid">
    <canvas ref="canvas" tabindex="-1" class="scene" :style="shown ? undefined : { opacity: 0 }" @pointerdown="canvas?.focus({ preventScroll: true })" @pointermove="move" @pointerleave="leave" />
    <div v-if="$slots.default" class="overlay-bar"><slot /></div>
  </div>
</template>
