// Real-time SPC Control Chart Renderer (Apache ECharts + HTML5 Canvas Offline Fallback)

export class SpcChartController {
  constructor(containerId, fallbackCanvasId) {
    this.container = document.getElementById(containerId);
    this.canvas = document.getElementById(fallbackCanvasId);
    this.chart = null;
    this.useEcharts = typeof window.echarts !== "undefined";

    if (this.useEcharts) {
      this.canvas.style.display = "none";
      this.chart = window.echarts.init(this.container);
      window.addEventListener("resize", () => this.chart && this.chart.resize());
    }
  }

  render(seriesPoints, metricMeta, meanVal, stdVal) {
    const ucl = meanVal + 3 * stdVal;
    const lcl = meanVal - 3 * stdVal;

    if (this.useEcharts && this.chart) {
      this.renderEcharts(seriesPoints, metricMeta, meanVal, ucl, lcl);
    } else {
      this.renderCanvasFallback(seriesPoints, metricMeta, meanVal, ucl, lcl);
    }
  }

  renderEcharts(points, meta, meanVal, ucl, lcl) {
    const labels = points.map((p) => p.label);
    const values = points.map((p) => p.val);
    const allVals = values.concat([ucl, lcl]);
    const minY = Math.min(...allVals);
    const maxY = Math.max(...allVals);
    const pad = Math.max((maxY - minY) * 0.15, 0.5);

    this.chart.setOption({
      animation: false,
      grid: { left: 54, right: 24, top: 24, bottom: 28 },
      tooltip: { trigger: "axis" },
      xAxis: {
        type: "category",
        data: labels,
        axisLine: { lineStyle: { color: "#334155" } },
        axisLabel: { color: "#8ea2c6", fontSize: 10 }
      },
      yAxis: {
        type: "value",
        min: +(minY - pad).toFixed(2),
        max: +(maxY + pad).toFixed(2),
        splitLine: { lineStyle: { color: "#1b2842" } },
        axisLabel: { color: "#8ea2c6", fontSize: 11 }
      },
      series: [
        {
          name: meta.label,
          type: "line",
          data: values,
          smooth: false,
          showSymbol: true,
          symbolSize: 5,
          lineStyle: { color: "#22d3ee", width: 2 },
          itemStyle: {
            color: (params) => (params.value > ucl || params.value < lcl ? "#ef4444" : "#22d3ee")
          },
          markLine: {
            silent: true,
            symbol: "none",
            data: [
              { yAxis: ucl, lineStyle: { color: "#ef4444", type: "dashed" }, label: { formatter: "UCL +3σ", color: "#ef4444" } },
              { yAxis: meanVal, lineStyle: { color: "#10b981", type: "dotted" }, label: { formatter: "X̄", color: "#10b981" } },
              { yAxis: lcl, lineStyle: { color: "#ef4444", type: "dashed" }, label: { formatter: "LCL -3σ", color: "#ef4444" } }
            ]
          }
        }
      ]
    });
  }

  renderCanvasFallback(points, meta, meanVal, ucl, lcl) {
    const rect = this.container.getBoundingClientRect();
    const w = Math.max(300, Math.floor(rect.width));
    const h = Math.max(240, Math.floor(rect.height));
    if (this.canvas.width !== w || this.canvas.height !== h) {
      this.canvas.width = w;
      this.canvas.height = h;
    }
    const ctx = this.canvas.getContext("2d");
    ctx.clearRect(0, 0, w, h);

    const padL = 52, padR = 20, padT = 20, padB = 26;
    const plotW = w - padL - padR;
    const plotH = h - padT - padB;

    const vals = points.map((p) => p.val);
    const all = vals.concat([ucl, lcl, meanVal]);
    const rawMin = Math.min(...all);
    const rawMax = Math.max(...all);
    const span = Math.max(rawMax - rawMin, 1.0);
    const minY = rawMin - span * 0.12;
    const maxY = rawMax + span * 0.12;

    const mapY = (v) => padT + plotH - ((v - minY) / (maxY - minY)) * plotH;

    // Grid lines
    ctx.strokeStyle = "#1b2842";
    ctx.lineWidth = 1;
    for (let i = 0; i <= 4; i++) {
      const y = padT + (plotH * i) / 4;
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(w - padR, y);
      ctx.stroke();

      const labelVal = maxY - ((maxY - minY) * i) / 4;
      ctx.fillStyle = "#8ea2c6";
      ctx.font = "11px Consolas, monospace";
      ctx.fillText(labelVal.toFixed(1), 6, y + 4);
    }

    // UCL / Mean / LCL lines
    const drawLimit = (val, color, text) => {
      const y = mapY(val);
      ctx.save();
      ctx.strokeStyle = color;
      ctx.setLineDash([5, 4]);
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(w - padR, y);
      ctx.stroke();
      ctx.fillStyle = color;
      ctx.font = "10px Consolas, monospace";
      ctx.fillText(text, w - padR - 54, y - 4);
      ctx.restore();
    };
    drawLimit(ucl, "#ef4444", "UCL +3σ");
    drawLimit(meanVal, "#10b981", "X̄ Mean");
    drawLimit(lcl, "#ef4444", "LCL -3σ");

    if (points.length < 2) return;

    // Data curve
    ctx.strokeStyle = "#22d3ee";
    ctx.lineWidth = 2;
    ctx.beginPath();
    points.forEach((p, idx) => {
      const x = padL + (idx / Math.max(points.length - 1, 1)) * plotW;
      const y = mapY(p.val);
      if (idx === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    });
    ctx.stroke();

    // Points
    points.forEach((p, idx) => {
      const x = padL + (idx / Math.max(points.length - 1, 1)) * plotW;
      const y = mapY(p.val);
      const out = p.val > ucl || p.val < lcl;
      ctx.fillStyle = out ? "#ef4444" : "#22d3ee";
      ctx.beginPath();
      ctx.arc(x, y, out ? 4 : 2.5, 0, Math.PI * 2);
      ctx.fill();
    });
  }
}
