# Edge FDC & Real-time War Room（半導體機台邊緣高頻監控與即時戰情室系統）

本專案依據半導體廠區三大痛點規劃，採用 **後端 C++17（Edge Core + SECS/GEM 模擬器）** 與 **前端分離式 HTML5 / CSS3 / ES Module JS（戰情室儀表板）** 分層實作。

## 目錄架構

```text
edge-fdc-war-room/
├── backend/                     # C++17 後端（無第三方相依，使用 Winsock2 + STL）
│   ├── include/
│   │   ├── protocol.hpp         # HSMS / SECS-II (S6F11, S2F41) 二進位封包編解碼
│   │   ├── ring_buffer.hpp      # 無鎖環形緩衝區 (Lock-free SPSC Ring Buffer)
│   │   ├── fdc_engine.hpp       # 滑動視窗 Z-Score FDC 引擎與 AOI 邊緣預處理介面
│   │   └── ws_http_server.hpp   # 內嵌 HTTP 靜態/REST 與 RFC 6455 WebSocket 伺服器
│   └── src/
│       ├── fdc_engine.cpp       # 3-Sigma 自動鎖機、Sobel 邊緣特徵提取、PGM 異常快照落盤
│       ├── ws_http_server.cpp   # SHA-1 + Base64 WebSocket 握手與推播引擎
│       ├── edge_server.cpp      # 第一層：C++ 邊緣運算引擎主程式 (TCP:9000, Web/WS:8080)
│       └── simulator.cpp        # 10 台半導體機台 (ETCH-01~05, LITH-01~05) 模擬器
├── frontend/                    # 第二層：HTML / CSS / JS 分離式戰情室前端
│   ├── index.html               # 語意化儀表板結構
│   ├── css/style.css            # 戰情室深色工業風格與 CSS Grid 矩陣樣式
│   └── js/
│       ├── ws_client.js         # WebSocket (ws://localhost:8080) 與 REST API 客戶端
│       ├── spc_chart.js         # 即時 SPC 管制圖（ECharts + HTML5 Canvas 離線備援）
│       ├── wafer_map.js         # 互動式 300mm Wafer Map (HTML5 Canvas)
│       └── app.js               # 戰情室主控制器（警報彈窗、Recipe 下發、AOI 快照檢視）
├── build.bat                    # Windows MSVC 編譯腳本
├── run_demo.bat                 # 一鍵啟動後端、模擬器與戰情室網頁
└── CMakeLists.txt               # 跨平台 CMake 組態
```

## 編譯與執行

1. 執行編譯：
   ```bat
   build.bat
   ```
2. 啟動系統（或雙擊 `run_demo.bat`）：
   - 啟動邊緣伺服器：`bin\edge_server.exe`（預設監聽 TCP `9000` 接收 SECS-II，HTTP/WebSocket 預設嘗試 `8080`，若已被佔用會自動切換至 `8081`+，亦可直接指定 `bin\edge_server.exe 8081 9000`）
   - 啟動 10 台機台模擬器：`bin\simulator.exe 127.0.0.1 9000`
   - 瀏覽器開啟對應埠口（如 `http://localhost:8081`）
