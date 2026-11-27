// Interactive 300mm Wafer Map Renderer (HTML5 Canvas)

export class WaferMapController {
  constructor(canvasId, tooltipId, onSelectDefect) {
    this.canvas = document.getElementById(canvasId);
    this.tooltip = document.getElementById(tooltipId);
    this.ctx = this.canvas.getContext("2d");
    this.onSelectDefect = onSelectDefect;
    this.dies = [];
    this.dim = 25;
    this.currentDie = { x: -1, y: -1 };
    this.cellSize = 12;
    this.offset = 30;

    this.bindEvents();
  }

  bindEvents() {
    this.canvas.addEventListener("mousemove", (e) => {
      const hit = this.hitTest(e);
      if (!hit) {
        this.tooltip.classList.add("hidden");
        return;
      }
      const statusText = hit.s === 3 ? "Defect / Hold" : hit.s === 2 ? "Drift Warn" : hit.s === 1 ? "Pass" : "Untested";
      this.tooltip.textContent = `Die (${hit.x}, ${hit.y}) | ${statusText}${hit.sid ? ` | Snap #${hit.sid}` : ""}`;
      this.tooltip.style.left = `${e.offsetX + 12}px`;
      this.tooltip.style.top = `${e.offsetY - 10}px`;
      this.tooltip.classList.remove("hidden");
    });

    this.canvas.addEventListener("mouseleave", () => {
      this.tooltip.classList.add("hidden");
    });

    this.canvas.addEventListener("click", (e) => {
      const hit = this.hitTest(e);
      if (hit && hit.sid > 0 && this.onSelectDefect) {
        this.onSelectDefect(hit.sid);
      }
    });
  }

  hitTest(e) {
    const rect = this.canvas.getBoundingClientRect();
    const scaleX = this.canvas.width / rect.width;
    const scaleY = this.canvas.height / rect.height;
    const cx = e.offsetX * scaleX;
    const cy = e.offsetY * scaleY;

    const gx = Math.floor((cx - this.offset) / this.cellSize);
    const gy = Math.floor((cy - this.offset) / this.cellSize);
    return this.dies.find((d) => d.x === gx && d.y === gy) || null;
  }

  update(waferData, currentDie) {
    this.dies = waferData.dies || [];
    this.dim = waferData.dim || 25;
    if (currentDie) this.currentDie = currentDie;
    this.render();
  }

  render() {
    const w = this.canvas.width;
    const h = this.canvas.height;
    const ctx = this.ctx;
    ctx.clearRect(0, 0, w, h);

    const usable = Math.min(w, h) - 40;
    this.cellSize = usable / this.dim;
    this.offset = (w - this.cellSize * this.dim) / 2;

    // Outer 300mm wafer silicon disc silhouette
    const center = w / 2;
    const radius = (this.cellSize * this.dim) / 2 + 6;
    ctx.save();
    ctx.beginPath();
    ctx.arc(center, center, radius, 0, Math.PI * 2);
    ctx.fillStyle = "#09101d";
    ctx.fill();
    ctx.lineWidth = 2;
    ctx.strokeStyle = "#2b3e63";
    ctx.stroke();
    ctx.restore();

    const colors = {
      0: "#1e293b", // untested
      1: "#10b981", // pass
      2: "#f59e0b", // warn/drift
      3: "#ef4444"  // fail/defect
    };

    for (const d of this.dies) {
      const px = this.offset + d.x * this.cellSize;
      const py = this.offset + d.y * this.cellSize;
      ctx.fillStyle = colors[d.s] || "#1e293b";
      ctx.fillRect(px + 1, py + 1, this.cellSize - 2, this.cellSize - 2);

      if (d.x === this.currentDie.x && d.y === this.currentDie.y) {
        ctx.strokeStyle = "#22d3ee";
        ctx.lineWidth = 1.8;
        ctx.strokeRect(px + 0.5, py + 0.5, this.cellSize - 1, this.cellSize - 1);
      }
    }
  }
}
