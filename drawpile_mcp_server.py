#!/usr/bin/env python3
"""
Drawpile MCP Server for Antigravity (Zero Shizuku)

Bridges Antigravity (MCP over stdio JSON-RPC 2.0) to Drawpile Android's
embedded TCP MCP Bridge at 127.0.0.1:9877.
"""

import argparse
import base64
import json
import os
import socket
import sys
import threading
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

DRAWPILE_HOST = os.environ.get("DRAWPILE_MCP_HOST", "127.0.0.1")
DRAWPILE_PORT = int(os.environ.get("DRAWPILE_MCP_PORT", "9877"))

HEAVY_COMMANDS = {"save_document", "export_image", "open_document", "apply_filter", "batch_commands"}
QUICK_COMMANDS = {"ping", "get_drawpile_info", "get_document_info", "get_layer_info"}


def _default_timeout_for(command: str) -> float:
    if command in HEAVY_COMMANDS:
        return 120.0
    if command in QUICK_COMMANDS:
        return 20.0
    return 45.0


class DrawpileBridgeClient:
    def __init__(self, host: str, port: int) -> None:
        self.host = host
        self.port = port
        self._lock = threading.Lock()
        self._sock: Optional[socket.socket] = None
        self._rx_buf = bytearray()

    def _close_locked(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except Exception:
                pass
            self._sock = None
        self._rx_buf.clear()

    def _connect_locked(self, timeout: float) -> socket.socket:
        if self._sock is not None:
            return self._sock
        sock = socket.create_connection((self.host, self.port), timeout=timeout)
        try:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        except Exception:
            pass
        self._sock = sock
        self._rx_buf.clear()
        return sock

    def exchange(self, payload: Dict[str, Any], timeout: float = 45.0, retry_on_eof: bool = True) -> Dict[str, Any]:
        raw = (json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8")
        with self._lock:
            attempts = 2 if retry_on_eof else 1
            last_err: Optional[Exception] = None
            for attempt in range(attempts):
                try:
                    sock = self._connect_locked(min(timeout, 5.0))
                    sock.settimeout(timeout)
                    sock.sendall(raw)
                    while True:
                        nl = self._rx_buf.find(b"\n")
                        if nl != -1:
                            line = bytes(self._rx_buf[:nl]).decode("utf-8", errors="replace").strip()
                            del self._rx_buf[: nl + 1]
                            if not line:
                                continue
                            return json.loads(line)
                        chunk = sock.recv(65536)
                        if not chunk:
                            if self._rx_buf:
                                line = bytes(self._rx_buf).decode("utf-8", errors="replace").strip()
                                self._close_locked()
                                if line:
                                    return json.loads(line)
                            raise ConnectionResetError("Drawpile bridge closed connection")
                        self._rx_buf.extend(chunk)
                except (BrokenPipeError, ConnectionResetError, EOFError) as e:
                    last_err = e
                    self._close_locked()
                    if attempt + 1 < attempts:
                        continue
                    raise
                except Exception:
                    self._close_locked()
                    raise
            raise RuntimeError(str(last_err))


_CLIENT = DrawpileBridgeClient(DRAWPILE_HOST, DRAWPILE_PORT)


def _tcp_exchange(payload: Dict[str, Any], timeout: float = 45.0) -> Dict[str, Any]:
    cmd = str(payload.get("command", ""))
    return _CLIENT.exchange(payload, timeout=timeout, retry_on_eof=(cmd in QUICK_COMMANDS))


def _ensure_drawpile_running() -> None:
    try:
        resp = _tcp_exchange({"command": "ping"}, timeout=2.0)
        if resp.get("status") == "success":
            return
    except (ConnectionRefusedError, OSError) as exc:
        raise RuntimeError(
            f"Cannot connect to Drawpile MCP bridge at {DRAWPILE_HOST}:{DRAWPILE_PORT} ({exc}). "
            "Please open the modified Drawpile app once on your device; its Foreground Service "
            "will then keep MCP alive in the background and while the screen is locked."
        ) from exc


def send_drawpile_command(
    command: str,
    params: Optional[Dict[str, Any]] = None,
    timeout: Optional[float] = None,
) -> Dict[str, Any]:
    _ensure_drawpile_running()
    eff_timeout = timeout if timeout is not None else _default_timeout_for(command)
    payload: Dict[str, Any] = {
        "command": command,
        "params": params or {},
        "timeout_ms": int(eff_timeout * 1000),
    }
    resp = _tcp_exchange(payload, timeout=eff_timeout + 5.0)
    if resp.get("status") != "success":
        raise RuntimeError(resp.get("error", "Unknown error from Drawpile"))
    return resp.get("result", {})


TOOLS: List[Dict[str, Any]] = [
    {
        "name": "get_drawpile_info",
        "description": (
            "Get Drawpile application status, version, Foreground Service / WakeLock / lockscreen state, "
            "active canvas summary, and current brush/color settings."
        ),
        "inputSchema": {"type": "object", "properties": {}, "required": []},
    },
    {
        "name": "get_document_info",
        "description": (
            "Get active Drawpile canvas dimensions, offset, background color, active layer, "
            "full recursive layer tree, and annotations."
        ),
        "inputSchema": {"type": "object", "properties": {}, "required": []},
    },
    {
        "name": "get_layer_info",
        "description": "Get detailed properties and bounds of a layer by name/id (or active layer if omitted).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "layer_name": {"type": "string"},
                "layer_id": {"type": "integer"},
            },
        },
    },
    {
        "name": "get_canvas_screenshot",
        "description": "Capture a live PNG or JPEG screenshot of the Drawpile canvas or app window.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "target": {"type": "string", "enum": ["canvas", "window"], "default": "canvas"},
                "max_dimension": {"type": "integer", "default": 1024},
                "output_path": {
                    "type": "string",
                    "default": "/data/user/0/com.agy/files/.gemini/drawpile_screenshot.png",
                },
                "format": {"type": "string", "enum": ["png", "jpeg"], "default": "png"},
                "quality": {"type": "integer"},
            },
        },
    },
    {
        "name": "create_document",
        "description": "Create and open a new blank Drawpile canvas with specified width, height, and background color.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "width": {"type": "integer", "default": 1080},
                "height": {"type": "integer", "default": 1920},
                "background_color": {"type": "string", "default": "#ffffff"},
                "layer_name": {"type": "string", "default": "Layer 1"},
            },
        },
    },
    {
        "name": "open_document",
        "description": "Open an existing image or Drawpile project (.ora, .dpcs, .dppr, .psd, .png, .jpg, .webp, .qoi).",
        "inputSchema": {
            "type": "object",
            "properties": {"file_path": {"type": "string"}},
            "required": ["file_path"],
        },
    },
    {
        "name": "save_document",
        "description": "Save or export the active Drawpile canvas to .ora, .dpcs, .dppr, .psd, .png, .jpg, .webp, or .qoi.",
        "inputSchema": {
            "type": "object",
            "properties": {"file_path": {"type": "string"}},
            "required": ["file_path"],
        },
    },
    {
        "name": "create_layer",
        "description": "Create a new paint or group layer in the active Drawpile canvas and make it active.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "name": {"type": "string", "default": "Layer"},
                "type": {"type": "string", "enum": ["paintlayer", "grouplayer"], "default": "paintlayer"},
                "parent_name": {"type": "string"},
                "above_layer": {"type": "string"},
                "opacity": {"type": "integer", "default": 255},
                "blending_mode": {"type": "string", "default": "normal"},
                "visible": {"type": "boolean", "default": True},
                "clip": {"type": "boolean", "default": False},
                "isolated": {"type": "boolean", "default": False},
            },
        },
    },
    {
        "name": "modify_layer",
        "description": "Modify layer properties (new_name, visible, opacity, blending_mode, clip, isolated, alpha_locked, set_active) or duplicate/merge_down/delete.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "layer_name": {"type": "string"},
                "layer_id": {"type": "integer"},
                "operation": {"type": "string", "enum": ["update", "delete", "duplicate", "merge_down"], "default": "update"},
                "new_name": {"type": "string"},
                "visible": {"type": "boolean"},
                "opacity": {"type": "integer"},
                "blending_mode": {"type": "string"},
                "clip": {"type": "boolean"},
                "isolated": {"type": "boolean"},
                "alpha_locked": {"type": "boolean"},
                "set_active": {"type": "boolean"},
            },
        },
    },
    {
        "name": "set_brush_and_colors",
        "description": "Set foreground/background colors, brush size, opacity, hardness, spacing, blending_mode, or eraser_mode.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "foreground_color": {"type": "string"},
                "background_color": {"type": "string"},
                "brush_size": {"type": "number"},
                "opacity": {"type": "number"},
                "hardness": {"type": "number"},
                "spacing": {"type": "number"},
                "blending_mode": {"type": "string"},
                "eraser_mode": {"type": "boolean"},
            },
        },
    },
    {
        "name": "paint_strokes",
        "description": "Paint smooth pressure-tapered strokes (line, rect, ellipse, polygon, path) onto a Drawpile paint layer.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "layer_name": {"type": "string"},
                "layer_id": {"type": "integer"},
                "color": {"type": "string"},
                "brush_size": {"type": "number"},
                "opacity": {"type": "number"},
                "eraser_mode": {"type": "boolean"},
                "stroke_style": {"type": "string", "enum": ["ForegroundColor", "BackgroundColor"], "default": "ForegroundColor"},
                "strokes": {
                    "type": "array",
                    "items": {
                        "type": "object",
                        "properties": {
                            "kind": {"type": "string", "enum": ["line", "rect", "ellipse", "polygon", "path"]},
                            "x1": {"type": "number"}, "y1": {"type": "number"},
                            "x2": {"type": "number"}, "y2": {"type": "number"},
                            "pressure1": {"type": "number"}, "pressure2": {"type": "number"},
                            "brush_size": {"type": "number"},
                            "x": {"type": "number"}, "y": {"type": "number"},
                            "width": {"type": "number"}, "height": {"type": "number"},
                            "points": {"type": "array", "items": {"type": "object"}},
                            "closed": {"type": "boolean"},
                        },
                    },
                },
            },
            "required": ["strokes"],
        },
    },
    {
        "name": "draw_shapes",
        "description": (
            "Render anti-aliased 2D graphics (fill, rect, rounded rect, ellipse, circle, line, "
            "polygon, polyline, SVG path with OddEvenFill/WindingFill, styled text, gradients) onto a paint layer."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "layer_name": {"type": "string"},
                "layer_id": {"type": "integer"},
                "region_x": {"type": "integer", "default": 0},
                "region_y": {"type": "integer", "default": 0},
                "region_width": {"type": "integer"},
                "region_height": {"type": "integer"},
                "shapes": {"type": "array", "items": {"type": "object"}},
            },
            "required": ["shapes"],
        },
    },
    {
        "name": "add_vector_svg",
        "description": "Render scalable SVG graphics onto a Drawpile layer (creates layer if needed).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "layer_name": {"type": "string"},
                "layer_id": {"type": "integer"},
                "svg": {"type": "string"},
            },
            "required": ["svg"],
        },
    },
    {
        "name": "apply_filter",
        "description": "Apply a pixel filter ('gaussian blur', 'blur', 'invert', 'grayscale', 'threshold', 'pixelize') to a layer.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "filter_name": {"type": "string"},
                "layer_name": {"type": "string"},
                "layer_id": {"type": "integer"},
                "config": {"type": "object"},
                "x": {"type": "integer", "default": 0},
                "y": {"type": "integer", "default": 0},
                "width": {"type": "integer"},
                "height": {"type": "integer"},
            },
            "required": ["filter_name"],
        },
    },
    {
        "name": "manage_annotations",
        "description": "Create, edit, reshape, or delete Drawpile floating text annotations.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "operation": {"type": "string", "enum": ["create", "edit", "reshape", "delete"], "default": "create"},
                "id": {"type": "integer"},
                "x": {"type": "integer"}, "y": {"type": "integer"},
                "width": {"type": "integer"}, "height": {"type": "integer"},
                "text": {"type": "string"},
                "background_color": {"type": "string"},
            },
        },
    },
    {
        "name": "manage_selection",
        "description": "Create or modify the active canvas selection (select_rect, select_all, clear, invert, fill, clear_area).",
        "inputSchema": {
            "type": "object",
            "properties": {
                "operation": {
                    "type": "string",
                    "enum": ["select_rect", "select_all", "clear", "invert", "fill", "clear_area"],
                    "default": "select_rect",
                },
                "x": {"type": "integer"}, "y": {"type": "integer"},
                "width": {"type": "integer"}, "height": {"type": "integer"},
                "color": {"type": "string"},
                "blending_mode": {"type": "string"},
                "opacity": {"type": "number"},
            },
        },
    },
    {
        "name": "control_ui_and_view",
        "description": "Undo/redo, resize canvas, set background color, control zoom/rotation/mirror/flip, or manage Foreground Service / battery exemption.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "undo": {"type": "boolean"},
                "redo": {"type": "boolean"},
                "resize_canvas": {"type": "object"},
                "set_background_color": {"type": "string"},
                "zoom_level": {"type": "number"},
                "zoom_to_fit": {"type": "boolean"},
                "reset_zoom": {"type": "boolean"},
                "rotation": {"type": "number"},
                "mirror": {"type": "boolean"},
                "flip": {"type": "boolean"},
                "foreground_service": {"type": "boolean"},
                "request_battery_exemption": {"type": "boolean"},
                "action_id": {"type": "string"},
                "list_actions": {"type": "boolean"},
            },
        },
    },
    {
        "name": "batch_commands",
        "description": "Execute multiple Drawpile MCP commands sequentially in one round-trip on the Qt main thread.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "commands": {
                    "type": "array",
                    "items": {
                        "type": "object",
                        "properties": {
                            "command": {"type": "string"},
                            "params": {"type": "object"},
                        },
                        "required": ["command"],
                    },
                },
                "refresh_once": {"type": "boolean", "default": True},
                "continue_on_error": {"type": "boolean", "default": False},
            },
            "required": ["commands"],
        },
    },
]


def handle_tool_call(name: str, args: Dict[str, Any]) -> Dict[str, Any]:
    res = send_drawpile_command(name, args)
    if name == "get_canvas_screenshot" and "image_base64" in res:
        b64 = res.pop("image_base64")
        mime = res.pop("mime_type", "image/png")
        out_path = res.get("file_path")
        if out_path:
            try:
                p = Path(out_path)
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(base64.b64decode(b64))
                res["saved_to_disk"] = True
            except Exception as e:
                res["saved_to_disk"] = False
                res["save_error"] = str(e)
        return {
            "content": [
                {"type": "text", "text": json.dumps(res, indent=2, ensure_ascii=False)},
                {"type": "image", "data": b64, "mimeType": mime},
            ]
        }
    return {
        "content": [
            {"type": "text", "text": json.dumps(res, indent=2, ensure_ascii=False)}
        ]
    }


def _read_mcp_message() -> Tuple[Optional[Dict[str, Any]], bool]:
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None, False
        stripped = line.strip()
        if not stripped:
            continue
        if stripped.lower().startswith(b"content-length:"):
            length = int(stripped.split(b":", 1)[1].strip())
            while True:
                hdr = sys.stdin.buffer.readline()
                if not hdr or hdr.strip() == b"":
                    break
            body = sys.stdin.buffer.read(length)
            return json.loads(body.decode("utf-8")), True
        return json.loads(stripped.decode("utf-8")), False


def _write_mcp_message(msg: Dict[str, Any], use_content_length: bool) -> None:
    raw = json.dumps(msg, ensure_ascii=False).encode("utf-8")
    if use_content_length:
        header = f"Content-Length: {len(raw)}\r\n\r\n".encode("ascii")
        sys.stdout.buffer.write(header + raw)
    else:
        sys.stdout.buffer.write(raw + b"\n")
    sys.stdout.buffer.flush()


def serve_stdio() -> None:
    while True:
        try:
            msg, framed = _read_mcp_message()
        except Exception as e:
            _write_mcp_message({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": str(e)}}, False)
            continue

        if msg is None:
            break

        req_id = msg.get("id")
        method = msg.get("method", "")
        params = msg.get("params") or {}

        if req_id is None:
            continue

        try:
            if method == "initialize":
                result = {
                    "protocolVersion": params.get("protocolVersion", "2024-11-05"),
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "drawpile-mcp", "version": "1.0.0"},
                }
                _write_mcp_message({"jsonrpc": "2.0", "id": req_id, "result": result}, framed)
            elif method == "ping":
                _write_mcp_message({"jsonrpc": "2.0", "id": req_id, "result": {}}, framed)
            elif method == "tools/list":
                _write_mcp_message({"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}}, framed)
            elif method == "tools/call":
                tname = params.get("name", "")
                targs = params.get("arguments") or {}
                res = handle_tool_call(tname, targs)
                _write_mcp_message({"jsonrpc": "2.0", "id": req_id, "result": res}, framed)
            else:
                _write_mcp_message(
                    {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": f"Method not found: {method}"}},
                    framed,
                )
        except Exception as e:
            _write_mcp_message(
                {"jsonrpc": "2.0", "id": req_id, "result": {"content": [{"type": "text", "text": f"Error: {e}"}], "isError": True}},
                framed,
            )


def main() -> None:
    parser = argparse.ArgumentParser(description="Drawpile MCP Server (Antigravity)")
    parser.add_argument("--cli", nargs=2, metavar=("TOOL", "JSON_ARGS"), help="Call a single tool from CLI and print JSON result")
    args = parser.parse_args()

    if args.cli:
        tname, raw_args = args.cli
        parsed_args = json.loads(raw_args) if raw_args else {}
        res = handle_tool_call(tname, parsed_args)
        print(res["content"][0]["text"])
        return

    serve_stdio()


if __name__ == "__main__":
    main()
