// WebSocket + REST API Client for C++ Edge Core Server (ws://localhost:8080)

export class EdgeWarRoomClient {
  constructor({ onTelemetry, onStatusChange }) {
    this.onTelemetry = onTelemetry;
    this.onStatusChange = onStatusChange;
    this.ws = null;
    this.reconnectTimer = null;

    // Support both http://localhost:8080 and opening index.html directly via file://
    const host = window.location.hostname || "localhost";
    const port = window.location.port || "8080";
    this.httpBase = window.location.protocol.startsWith("http")
      ? `${window.location.protocol}//${host}:${port}`
      : "http://localhost:8080";
    this.wsUrl = `ws://${host}:${port}`;
  }

  connect() {
    if (this.ws && (this.ws.readyState === WebSocket.OPEN || this.ws.readyState === WebSocket.CONNECTING)) {
      return;
    }

    this.onStatusChange(false, `連線中 (${this.wsUrl})`);
    try {
      this.ws = new WebSocket(this.wsUrl);
    } catch (err) {
      this.scheduleReconnect();
      return;
    }

    this.ws.addEventListener("open", () => {
      this.onStatusChange(true, `已連線 (${this.wsUrl})`);
    });

    this.ws.addEventListener("message", (event) => {
      try {
        const data = JSON.parse(event.data);
        if (data.type === "telemetry") {
          this.onTelemetry(data);
        }
      } catch (e) {
        console.error("Failed to parse WS telemetry:", e);
      }
    });

    this.ws.addEventListener("close", () => {
      this.onStatusChange(false, "連線中斷，重新連線中...");
      this.scheduleReconnect();
    });

    this.ws.addEventListener("error", () => {
      this.onStatusChange(false, "WebSocket 連線異常");
    });
  }

  scheduleReconnect() {
    if (this.reconnectTimer) return;
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      this.connect();
    }, 1500);
  }

  async sendCommand(payload) {
    const res = await fetch(`${this.httpBase}/api/command`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload)
    });
    return res.json();
  }

  async fetchWaferMap(toolIndex) {
    const res = await fetch(`${this.httpBase}/api/wafer/${toolIndex}`);
    return res.json();
  }

  async fetchSnapshot(snapshotId) {
    const res = await fetch(`${this.httpBase}/api/snapshot/${snapshotId}`);
    return res.json();
  }
}
