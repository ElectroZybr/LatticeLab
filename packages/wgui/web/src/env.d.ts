// What the Electron preload adds to the page.
interface Window {
  wguiNotify?: { show?(options: { title: string; body: string }): void };
}

declare module "cytoscape" {
  export interface CyPosition { x: number; y: number }
  export interface CyElement {
    id(): string;
    isParent(): boolean;
    isEdge(): boolean;
    data(): Record<string, unknown>;
    data(key: string): unknown;
    data(obj: Record<string, unknown>): this;
    position(): CyPosition;
    position(pos: CyPosition): this;
    descendants(): CyCollection;
    toggleClass(cls: string, state?: boolean): this;
    renderedMidpoint?(): CyPosition;
    remove(): this;
  }
  export interface CyCollection {
    readonly length: number;
    forEach(fn: (el: CyElement) => void): void;
    map<T>(fn: (el: CyElement) => T): T[];
    filter(fn: (el: CyElement) => boolean): CyCollection;
    data(obj: Record<string, unknown>): this;
    remove(): this;
  }
  export interface CyEvent {
    target: CyElement | CyCore;
    renderedPosition?: CyPosition;
  }
  export interface CyCore {
    width(): number;
    height(): number;
    zoom(): number;
    zoom(level: number): this;
    pan(): CyPosition;
    center(): this;
    resize(): this;
    fit(eles?: CyCollection, padding?: number): this;
    style(sheet: Record<string, unknown>[]): this;
    startBatch(): void;
    endBatch(): void;
    add(eles: unknown): CyCollection;
    elements(): CyCollection;
    nodes(): CyCollection;
    edges(): CyCollection;
    getElementById(id: string): CyCollection;
    layout(options: Record<string, unknown>): { run(): void };
    on(events: string, handler: (event: CyEvent) => void): this;
    on(events: string, selector: string, handler: (event: CyEvent) => void): this;
    destroy(): void;
  }
  interface CytoscapeFactory {
    (options: Record<string, unknown>): CyCore;
    use(extension: unknown): void;
  }
  const cytoscape: CytoscapeFactory;
  export default cytoscape;
}

declare module "cytoscape-fcose" {
  const fcose: unknown;
  export default fcose;
}

declare module "*.css";
