// Short movements of the layout, shared by the grid and the areas.
const SlideMs = 200;
const easeOut = (progress) => 1 - (1 - progress) ** 3;

// Timed on the window that shows the movement: a timer of the main one stops while that window is minimized.
export function tween(view, frame, done) {
  const duration = view.matchMedia("(prefers-reduced-motion: reduce)").matches ? 0 : SlideMs;
  const started = view.performance.now();
  const step = () => {
    const progress = duration ? Math.min((view.performance.now() - started) / duration, 1) : 1;
    frame(easeOut(progress));
    if (progress < 1) return view.requestAnimationFrame(step);
    done?.();
  };
  view.requestAnimationFrame(step);
}
