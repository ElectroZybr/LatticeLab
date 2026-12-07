// Shared helpers for Dockview maps and background groups.
const HoleId = "background-hole";
export const holeIdOf = (windowName) => `${HoleId}-${windowName}`;
export const isHole = (id) => id === HoleId || id.startsWith(`${HoleId}-`);
export const defaultEdge = (tabs) => (tabs === "icons" ? "left" : "top");
const letters = { HORIZONTAL: "h", VERTICAL: "v" };
const perpendicular = { h: "v", v: "h" };

// The split holding a group, whether the group closes it and the groups beside it; null when the group has no neighbour to give its place to.
export function placeOf(grid, id) {
  const search = (branch, letter) => {
    const shown = branch.data.filter((child) => child.visible !== false);
    for (const child of branch.data) {
      if (child.type === "leaf" && child.data.id === id) return shown.length > 1 ? { letter, last: child === shown.at(-1), hasSplit: shown.some((other) => other.type === "branch"), neighbours: shown.filter((other) => other.type === "leaf" && other !== child).map((other) => other.data.id) } : null;
      const found = child.type === "branch" ? search(child, perpendicular[letter]) : undefined;
      if (found !== undefined) return found;
    }
    return undefined;
  };
  return search(grid.root, letters[grid.orientation]) ?? null;
}

// Where a new child goes to lie between two neighbouring parts of the tree that hold these groups.
export function placeBetween(grid, before, after) {
  const holds = (node, id) => (node.type === "leaf" ? node.data.id === id : node.data.some((child) => holds(child, id)));
  const search = (branch, path) => {
    const first = branch.data.findIndex((child) => holds(child, before));
    const next = branch.data.findIndex((child, index) => index > first && child.visible !== false);
    if (first >= 0 && next >= 0 && holds(branch.data[next], after)) return [...path, next];
    for (const [index, child] of branch.data.entries()) {
      const found = child.type === "branch" ? search(child, [...path, index]) : null;
      if (found) return found;
    }
    return null;
  };
  return search(grid.root, []);
}
