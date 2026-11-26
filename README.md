# Drawpile 2.3.1 MCP Mod for Antigravity (Zero Shizuku)

Modified build of **Drawpile 2.3.1 (`arm64-v8a`)** with an embedded **Antigravity MCP TCP bridge** (`127.0.0.1:9877`) that runs in the background and while the screen is off/locked **without Shizuku (`rish`)**.

## Architecture
- **Java Lifecycle & Foreground Service (`classes2.dex`)**:
  - `net.drawpile.android.McpApplication`: Extends `QtApplication`, sets `QT_BLOCK_EVENT_LOOPS_WHEN_SUSPENDED=0`, applies `WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON` to keep the screen awake while Drawpile is open in the foreground, auto-starts `McpForegroundService` on activity launch, and loads `libdrawpile_mcp_arm64-v8a.so` once `libDrawpile_arm64-v8a.so` is mapped.
  - `net.drawpile.android.McpForegroundService`: `specialUse` Foreground Service (`Drawpile MCP Active`) holding a continuous `PARTIAL_WAKE_LOCK`, feeding headless `ImageReader` surfaces when the screen locks (`ACTION_SCREEN_OFF`), and handing back cleanly on unlock (`ACTION_USER_PRESENT`).
- **DEX & Manifest Patches (`scripts/patch_manifest.py`, `scripts/patch_dex.py`)**:
  - Enables `android.app.background_running=true`, declares `FOREGROUND_SERVICE_SPECIAL_USE`, `POST_NOTIFICATIONS`, and `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`.
  - NOPs `QtNative.m_activityPaused` guards in `runAction()` and `runPendingCppRunnablesOnAndroidThread()` so Qt main-thread events execute while paused or behind the lockscreen.
- **Embedded Native Bridge (`native/drawpile_mcp_bridge.cpp` → `libdrawpile_mcp_arm64-v8a.so`)**:
  - Listens on `127.0.0.1:9877`, exposes 18 commands over newline-delimited JSON using Drawpile's native Drawdance (`DP_*`) & C++ (`Document`, `net::Client`, `canvas::PaintEngine`, `tools::ToolController`, `QPainter`, `QSvgRenderer`) APIs.
- **MCP Server (`drawpile_mcp_server.py` + `drawpile-mcp`)**:
  - Stdio JSON-RPC 2.0 server and `--cli` tool runner with persistent keep-alive TCP client and zero Shizuku dependencies.

## Available Tools (18)
`get_drawpile_info`, `get_document_info`, `get_layer_info`, `get_canvas_screenshot`, `create_document`, `open_document`, `save_document`, `create_layer`, `modify_layer`, `set_brush_and_colors`, `paint_strokes`, `draw_shapes`, `add_vector_svg`, `apply_filter`, `manage_annotations`, `manage_selection`, `control_ui_and_view`, `batch_commands`.

## Download APK
Pre-built signed APK (`arm64-v8a`) is available on the [Releases](https://github.com/Comzvy/drawpile-mcp/releases/tag/v2.3.1-mcp) page:
- `Drawpile-2.3.1-30-36-arm64-v8a-mcp-signed.apk`

## Build From Source
```bash
python3 /storage/emulated/0/Documents/Mod/drawpile-mcp/scripts/build_all.py
```

Outputs signed APKs at:
- `/storage/emulated/0/Documents/Mod/Drawpile-2.3.1-30-36-arm64-v8a-mcp-signed.apk`
- `/storage/emulated/0/Download/1DMP/Programs/Drawpile-2.3.1-30-36-arm64-v8a-mcp-signed.apk`
