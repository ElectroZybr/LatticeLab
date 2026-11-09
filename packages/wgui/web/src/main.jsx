import React, { useRef, useState } from "react";
import { createRoot } from "react-dom/client";
import { DockviewReact, themeDark } from "dockview-react";
import "dockview-react/dist/styles/dockview.css";
import "./style.css";

const components = { empty: () => <div className="empty-panel" /> };

function EmptyWorkspace() {
  return <p className="watermark">Создайте панель кнопкой «Добавить панель»</p>;
}

function App() {
  const api = useRef(null);
  const nextId = useRef(1);
  const [ready, setReady] = useState(false);

  function addPanel(position) {
    const number = nextId.current++;
    return api.current.addPanel({
      id: `panel-${number}`,
      title: `Панель ${number}`,
      component: "empty",
      minimumWidth: 120,
      minimumHeight: 80,
      ...(position ? { position } : {}),
    });
  }

  function onReady(event) {
    api.current = event.api;
    const first = addPanel();
    const second = addPanel({ referencePanel: first.id, direction: "right" });
    addPanel({ referencePanel: second.id, direction: "below" });
    setReady(true);
  }

  return (
    <main className="workspace">
      <header>
        <div className="brand">
          Wgui <span>LatticeLab</span>
        </div>
        <button disabled={!ready} onClick={() => addPanel()}>
          Добавить панель
        </button>
      </header>
      <section className="dock-area" aria-label="Рабочее пространство">
        <DockviewReact
          theme={themeDark}
          components={components}
          watermarkComponent={EmptyWorkspace}
          onReady={onReady}
          dndStrategy="html5"
        />
      </section>
      <footer>Перетаскивайте вкладки для компоновки</footer>
    </main>
  );
}

createRoot(document.getElementById("root")).render(<App />);
