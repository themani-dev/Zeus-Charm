"""Speech engines for zeus-bridge. All audio is PCM s16le mono 16 kHz.

ZEUS_STT=stub|whisper   ZEUS_TTS=stub|piper   (default stub: no downloads needed, for wiring tests)
"""
import math, os, struct

RATE = 16000
STT_MODE = os.environ.get("ZEUS_STT", "stub")
TTS_MODE = os.environ.get("ZEUS_TTS", "stub")
_whisper = _piper = None


# Mouth shapes (visemes): 0 rest, 1 wide open (a), 2 mid (e), 3 wide narrow (i), 4 round open (o),
# 5 small round (u, w), 6 lips pressed (m b p), 7 lip-teeth (f v), 8 teeth/tongue consonants (slightly open).
_VISEME = {}
for chars, vis in (("ɑaɒæʌ", 1), ("ɛeɜɚəɐɝ", 2), ("iɪyɨ", 3), ("oɔɵ", 4), ("uʊw", 5), ("mbp", 6), ("fv", 7),
                   ("szʃʒtdnlɹrɾθðkgŋjhʧʤ", 8)):
    _VISEME.update(dict.fromkeys(chars, vis))


def visemes(alignments, rate):
    """(start_ms, viseme) events from Piper's per-phoneme sample counts (`rate` = Piper's sample rate)."""
    out, t, hold = [], 0.0, None  # hold: where a stress mark started; it belongs to the vowel after it
    for al in alignments:
        ch = al.phoneme
        if ch in "ˈˌ":
            hold = t if hold is None else hold
        elif ch != "ː":  # length mark: keep the previous shape
            vis = _VISEME.get(ch, 0)  # BOS/EOS, spaces and punctuation are rest
            start, hold = (t if hold is None else hold), None
            if not out or out[-1][1] != vis:
                out.append((int(start), vis))
        t += al.num_samples * 1000 / rate
    return out


def _load_whisper():
    global _whisper
    if _whisper is None:
        from faster_whisper import WhisperModel
        _whisper = WhisperModel(os.environ.get("ZEUS_WHISPER_MODEL", "base"), device="cpu", compute_type="int8")


def _load_piper():
    global _piper
    if _piper is None:
        from piper import PiperVoice
        _piper = PiperVoice.load(os.environ["ZEUS_PIPER_VOICE"], include_alignments=True)  # needs the onnx package


def warmup():
    """Load the real engines now so the first utterance is not slow."""
    if STT_MODE != "stub":
        _load_whisper()
    if TTS_MODE != "stub":
        _load_piper()


def rms(pcm: bytes) -> int:
    n = len(pcm) // 2
    if not n:
        return 0
    s = struct.unpack(f"<{n}h", pcm[: n * 2])
    return int(math.sqrt(sum(x * x for x in s) / n))


def stt(pcm: bytes) -> str:
    """Blocking speech-to-text; run in a thread."""
    if STT_MODE == "stub":
        return "hello zeus" if rms(pcm) > 0 else ""
    _load_whisper()
    import numpy as np
    audio = np.frombuffer(pcm, dtype=np.int16).astype(np.float32) / 32768.0
    segs, _ = _whisper.transcribe(
        audio, language=os.environ.get("ZEUS_LANG", "en"), vad_filter=True, beam_size=1,
        condition_on_previous_text=False, initial_prompt=os.environ.get("ZEUS_STT_HINT", "Zeus, Hermes."))
    return " ".join(s.text.strip() for s in segs).strip()


def tts(text: str):
    """Blocking text-to-speech for one sentence; returns (PCM, [(start_ms, viseme), ...]). Run in a thread."""
    if TTS_MODE == "stub":  # a short tone per word so mouth animation and playback can be tested
        out, ev = bytearray(), []
        for i, _ in enumerate(text.split()):
            f = 300 + 40 * (i % 5)
            ev += [(len(out) // 32, 1 + i % 5), (len(out) // 32 + 90, 0)]  # 32 bytes of 16 kHz s16 PCM per ms
            out += struct.pack(f"<{RATE // 8}h", *(int(6000 * math.sin(2 * math.pi * f * t / RATE)) for t in range(RATE // 8)))
        return bytes(out), ev
    _load_piper()
    import numpy as np
    pcm, ev, t0 = [], [], 0.0
    for c in _piper.synthesize(text, include_alignments=True):
        raw = c.audio_int16_bytes
        src = c.sample_rate
        ms = len(raw) / 2 / src * 1000
        ev += [(int(t0 + t), vis) for t, vis in visemes(c.phoneme_alignments or [], src)]  # no alignment: mouth stays shut
        t0 += ms
        if src != RATE:
            x = np.frombuffer(raw, dtype=np.int16).astype(np.float32)
            raw = np.interp(np.linspace(0, len(x) - 1, int(len(x) * RATE / src)), np.arange(len(x)), x).astype(np.int16).tobytes()
        pcm.append(raw)
    return b"".join(pcm), ev
