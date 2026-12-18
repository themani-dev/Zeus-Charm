#!/usr/bin/env python3
"""zeus-bridge: voice WebSocket <-> Hermes API.

Device -> bridge:  {"type":"listen"} + binary PCM frames + {"type":"end"}   hold-to-talk (PCM s16le mono 16 kHz)
                   {"type":"cancel"}                                        (also interrupts a reply in progress)
Bridge -> device:  {"type":"vis","e":[[ms,shape],...]} mouth shapes, ms from the first speech byte of the turn
                   binary PCM frames (reply speech), then {"type":"audio_end"}
                   {"type":"milestone"} when the reply congratulates you ("congrat...", "well done")
                   {"type":"error","text":"..."} (followed by audio_end)

Env:
  ZEUS_TOKEN      shared secret; device connects to /ws?token=... (unset = no auth, LAN testing only)
  HERMES_URL      e.g. http://127.0.0.1:8642   (unset or ZEUS_ECHO=1 -> echo mode, no Hermes needed)
  API_SERVER_KEY  Hermes API key (Bearer)
  HERMES_MODEL    model name sent to /v1/chat/completions (default "hermes-agent")
  HERMES_PROFILE  Hermes profile to talk to, routed via /p/<profile>/ (unset = default profile)
  ZEUS_PORT       listen port (default 8765)
  ZEUS_STT / ZEUS_TTS / ...  see voice.py
"""
import asyncio, hmac, json, logging, os, re
from aiohttp import ClientSession, ClientTimeout, WSMsgType, web

import voice

log = logging.getLogger("zeus-bridge")
TOKEN = os.environ.get("ZEUS_TOKEN", "")
HERMES_URL = os.environ.get("HERMES_URL", "").rstrip("/")
ECHO = os.environ.get("ZEUS_ECHO") == "1" or not HERMES_URL
KEY = os.environ.get("API_SERVER_KEY", "")
MODEL = os.environ.get("HERMES_MODEL", "hermes-agent")
PREFIX = f"/p/{os.environ['HERMES_PROFILE']}" if os.environ.get("HERMES_PROFILE") else ""
CHUNK = 2048  # bytes of PCM per WebSocket frame sent to the device (64 ms)
VIS_PER_MSG = 40  # mouth-shape events per message

SPOKEN_STYLE = ("You are speaking aloud through a small round desk device. Reply in one to three short, plain "
                "sentences. No markdown, lists, links, code or emoji.")

# Milestone = the reply congratulates the user.
_CONGRATS = re.compile(r"\bcongrat\w*|\bwell done\b", re.I)
_BOUNDARY = re.compile(r"(?<=[.!?])\s+|\n+")
_MD = re.compile(r"[*_`#>|~]+|\[([^\]]*)\]\([^)]*\)|https?://\S+")
_EMOJI = re.compile("[\U00010000-\U0010ffff☀-➿️]")


def spoken_text(s):
    """Strip markdown, links and emoji so TTS does not read them out."""
    s = _MD.sub(lambda m: m.group(1) or "", s)
    return _EMOJI.sub("", s).strip()


def pop_sentence(buf):
    """(sentence, rest) if buf holds a complete sentence of reasonable length, else None."""
    for m in _BOUNDARY.finditer(buf):
        if m.start() >= 12:
            return buf[: m.start()], buf[m.end():]
    return None


async def reply_stream(http, text, session_id):
    """Yield Hermes's reply as text deltas (OpenAI-compatible streaming endpoint)."""
    if ECHO:
        yield f"echo: {text}"
        return
    headers = {"Authorization": f"Bearer {KEY}", "X-Hermes-Session-Id": session_id}
    messages = [{"role": "system", "content": SPOKEN_STYLE}, {"role": "user", "content": text}]
    body = {"model": MODEL, "stream": True, "messages": messages}
    async with http.post(f"{HERMES_URL}{PREFIX}/v1/chat/completions", json=body, headers=headers) as r:
        if r.status != 200:
            raise RuntimeError(f"Hermes HTTP {r.status}: {(await r.text())[:200]}")
        async for raw in r.content:
            line = raw.decode().strip()
            if not line.startswith("data:") or line == "data: [DONE]":
                continue
            delta = json.loads(line[5:])["choices"][0].get("delta", {}).get("content")
            if delta:
                yield delta


async def speak_worker(ws, q):
    """Synthesize queued sentences in order; stream mouth-shape events then the PCM to the device. None ends the utterance."""
    sent = 0  # bytes of PCM sent this turn: the device's playback clock starts at the first byte
    try:
        while (piece := await q.get()) is not None:
            piece = spoken_text(piece)
            if not piece:
                continue
            pcm, events = await asyncio.to_thread(voice.tts, piece)
            t0 = sent // 32  # ms: 16 kHz s16 mono = 32 bytes per ms
            events = [[t0 + t, v] for t, v in events]
            for i in range(0, len(events), VIS_PER_MSG):  # small messages: the device reads unfragmented frames only
                await ws.send_json({"type": "vis", "e": events[i : i + VIS_PER_MSG]})
            for i in range(0, len(pcm), CHUNK):
                await ws.send_bytes(pcm[i : i + CHUNK])
            sent += len(pcm)
    finally:
        if not ws.closed:
            await ws.send_json({"type": "audio_end"})


async def turn(ws, http, pcm, session_id):
    """Hear `pcm`, ask Hermes, speak each reply sentence as it completes."""
    secs = len(pcm) / 2 / voice.RATE
    log.info("heard %.1fs rms=%d", secs, voice.rms(pcm))
    text = await asyncio.to_thread(voice.stt, pcm) if secs >= 0.3 else ""
    q = asyncio.Queue()
    worker = asyncio.create_task(speak_worker(ws, q))
    try:
        buf = full = ""
        if text:
            log.info("stt: %s", text)
            async for d in reply_stream(http, text, session_id):
                buf += d
                full += d
                while s := pop_sentence(buf):
                    await q.put(s[0])
                    buf = s[1]
            if _CONGRATS.search(full):
                await ws.send_json({"type": "milestone"})
            await q.put(buf)
        await q.put(None)
        await worker
    except BaseException:
        worker.cancel()
        raise


async def ws_handler(request):
    if TOKEN and not hmac.compare_digest(request.query.get("token", ""), TOKEN):
        raise web.HTTPUnauthorized()
    ws = web.WebSocketResponse(heartbeat=20, max_msg_size=4 * 1024 * 1024)
    await ws.prepare(request)
    session_id = f"zeus-{request.remote}"
    http = request.app["http"]
    log.info("device connected: %s", request.remote)
    rec = None   # bytearray while the device is holding the talk button
    task = None  # running turn, cancelled by barge-in

    async def run(coro):
        try:
            await coro
        except asyncio.CancelledError:
            raise
        except Exception as e:  # keep the socket alive; report to the device
            log.exception("turn failed")
            await ws.send_json({"type": "error", "text": str(e)[:200]})
            await ws.send_json({"type": "audio_end"})

    async for msg in ws:
        if msg.type == WSMsgType.BINARY:
            if rec is not None and len(rec) < voice.RATE * 2 * 30:  # cap one utterance at 30 s
                rec += msg.data
            continue
        if msg.type != WSMsgType.TEXT:
            continue
        try:
            kind = json.loads(msg.data).get("type")
        except ValueError:
            continue
        if kind in ("listen", "cancel") and task and not task.done():
            task.cancel()  # barge-in
        if kind == "listen":
            rec = bytearray()
        elif kind == "end" and rec is not None:
            pcm, rec = bytes(rec), None
            task = asyncio.create_task(run(turn(ws, http, pcm, session_id)))
        elif kind == "cancel":
            rec = None
    if task and not task.done():
        task.cancel()
    log.info("device disconnected")
    return ws


async def make_app():
    await asyncio.to_thread(voice.warmup)
    app = web.Application()
    app["http"] = ClientSession(timeout=ClientTimeout(total=300))
    app.router.add_get("/ws", ws_handler)
    app.router.add_get("/health", lambda r: web.json_response({"ok": True, "echo": ECHO}))
    app.on_cleanup.append(lambda a: a["http"].close())
    return app


if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO)
    log.info("mode: %s", "echo" if ECHO else f"hermes {HERMES_URL}")
    web.run_app(make_app(), host="0.0.0.0", port=int(os.environ.get("ZEUS_PORT", "8765")))
