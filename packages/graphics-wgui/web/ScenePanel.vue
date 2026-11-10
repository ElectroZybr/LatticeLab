<script>
import { Box } from "lucide-vue-next";

export const panel = { kind: "scene", title: "Сцена", icon: Box, underlay: true };
</script>

<script setup>
import { onMounted, onUnmounted, ref } from "vue";
import { client } from "wgui";

// The scene of the runtime under the grid of a window. The runtime pushes a frame every tick of its loop, paced by the
// rate of this screen; each animation frame draws the newest one and says it is shown. A hidden page draws nothing,
// says nothing, and the runtime stops drawing for it.
const props = defineProps({ window: { type: String, required: true } });
const canvas = ref(null);

const Vertex = `#version 300 es
out vec2 uv;
void main() {
  uv = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0;
  gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}`;
// Rows come top first and as BGRA: flip v and swap the channels.
const Fragment = `#version 300 es
precision mediump float;
uniform sampler2D frame;
in vec2 uv;
out vec4 color;
void main() { color = texture(frame, vec2(uv.x, 1.0 - uv.y)).bgra; }`;

let gl = null;
let stream = null;
let observer = null;
let view = null;
let animation = 0;
let latest = null;
let size = [0, 0];
let hz = 60;
let pointed = null;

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
    stream.open(...size, hz);
  }
}

function animate(now) {
  animation = view.requestAnimationFrame(animate);
  measure(now);
  if (pointed) {
    stream.pointer(...pointed);
    pointed = null;
  }
  if (!latest) return;
  const { width, height, pixels } = latest;
  latest = null;
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, width, height, 0, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
  gl.viewport(0, 0, canvas.value.width, canvas.value.height);
  gl.drawArrays(gl.TRIANGLES, 0, 3);
  stream.shown();
}

// A frame that came while another waits for the screen replaces it: that one is shown as skipped.
function receive(frame) {
  if (latest) stream.shown();
  latest = frame;
}

function move(event) {
  const bounds = canvas.value.getBoundingClientRect();
  const scale = view.devicePixelRatio || 1;
  pointed = [(event.clientX - bounds.left) * scale, (event.clientY - bounds.top) * scale];
}

onMounted(() => {
  view = canvas.value.ownerDocument.defaultView;
  gl = canvas.value.getContext("webgl2", { alpha: false, antialias: false, depth: false });
  gl.useProgram(program());
  gl.bindTexture(gl.TEXTURE_2D, gl.createTexture());
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
  gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);

  stream = client.frames(props.window, receive);
  observer = new ResizeObserver(([entry]) => {
    const scale = view.devicePixelRatio || 1;
    size = [
      Math.max(1, Math.round(entry.contentRect.width * scale)),
      Math.max(1, Math.round(entry.contentRect.height * scale)),
    ];
    [canvas.value.width, canvas.value.height] = size;
    stream.open(...size, hz);
  });
  observer.observe(canvas.value);
  animation = view.requestAnimationFrame(animate);
});

onUnmounted(() => {
  view.cancelAnimationFrame(animation);
  observer.disconnect();
  stream.close();
});
</script>

<template>
  <canvas ref="canvas" class="scene" @pointermove="move" />
</template>
