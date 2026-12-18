"""Smoke test against a running bridge: speak a question (or a 1 s tone), time the reply, assert audio came back.

  python smoke.py [ws-url]            tone through the stub engines (any host)
  Q="a question" python smoke.py      question spoken with the local TTS (run on the bridge host with its .env loaded)
"""
import asyncio, json, math, os, struct, sys, time, aiohttp, voice

URL = sys.argv[1] if len(sys.argv) > 1 else \
    f"ws://127.0.0.1:{os.environ.get('ZEUS_PORT', '8765')}/ws?token={os.environ.get('ZEUS_TOKEN', 't')}"


async def main():
    if os.environ.get("Q"):
        pcm, _ = voice.tts(os.environ["Q"])
    else:
        pcm = struct.pack("<16000h", *(int(8000 * math.sin(2 * math.pi * 440 * t / 16000)) for t in range(16000)))
    async with aiohttp.ClientSession() as s, s.ws_connect(URL) as ws:
        await ws.send_json({"type": "listen"})
        for i in range(0, len(pcm), 1024):
            await ws.send_bytes(pcm[i:i + 1024])
        t0 = time.time()
        await ws.send_json({"type": "end"})
        n = nvis = 0
        async for m in ws:
            if m.type == aiohttp.WSMsgType.BINARY:
                if not n:
                    print("%.2fs first audio byte" % (time.time() - t0))
                n += len(m.data)
                continue
            d = json.loads(m.data)
            nvis += len(d.get("e", []))
            if d["type"] != "vis":
                print("%.2fs %s %s" % (time.time() - t0, d["type"], d.get("text", "")))
            if d["type"] in ("audio_end", "error"):
                break
    print("audio total: %.1fs, %d mouth events" % (n / 32000, nvis))
    assert n > 0, "no speech came back"


asyncio.run(main())
