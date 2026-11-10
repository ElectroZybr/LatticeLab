<script>
import { Box } from "lucide-vue-next";

export const panel = { kind: "scene", title: "Сцена", icon: Box, underlay: true };
</script>

<script setup>
import { onMounted, onUnmounted, ref } from "vue";

// Stand-in for the viewport until the renderer draws here: checks the layer and its input.
const canvas = ref(null);
const pointer = ref(null);
let frame = 0;
let observer = null;

const dots = Array.from({ length: 220 }, () => ({
  x: Math.random(),
  y: Math.random(),
  vx: (Math.random() - 0.5) * 0.0012,
  vy: (Math.random() - 0.5) * 0.0012,
}));

function draw() {
  const element = canvas.value;
  const context = element.getContext("2d");
  const { width, height } = element;
  context.fillStyle = "#161618";
  context.fillRect(0, 0, width, height);
  context.fillStyle = "#42b883";
  for (const dot of dots) {
    dot.x = (dot.x + dot.vx + 1) % 1;
    dot.y = (dot.y + dot.vy + 1) % 1;
    context.beginPath();
    context.arc(dot.x * width, dot.y * height, 2.4, 0, Math.PI * 2);
    context.fill();
  }
  if (pointer.value) {
    context.strokeStyle = "rgba(255, 255, 245, 0.5)";
    context.strokeRect(pointer.value.x - 14, pointer.value.y - 14, 28, 28);
  }
  frame = requestAnimationFrame(draw);
}

function move(event) {
  const bounds = canvas.value.getBoundingClientRect();
  pointer.value = { x: event.clientX - bounds.left, y: event.clientY - bounds.top };
}

onMounted(() => {
  observer = new ResizeObserver(([entry]) => {
    canvas.value.width = Math.max(1, Math.round(entry.contentRect.width));
    canvas.value.height = Math.max(1, Math.round(entry.contentRect.height));
  });
  observer.observe(canvas.value);
  frame = requestAnimationFrame(draw);
});

onUnmounted(() => {
  cancelAnimationFrame(frame);
  observer.disconnect();
});
</script>

<template>
  <canvas ref="canvas" class="scene" @pointermove="move" />
</template>
