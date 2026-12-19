#!/usr/bin/env python3
"""
CordsFMRadio — Linux companion radio using ffplay (or mpv if installed).
Shares config/CordsFMRadio.ini and music/ with the Windows/Wine .asi mod.
"""

from __future__ import annotations

import argparse
import configparser
import os
import random
import re
import select
import shutil
import subprocess
import sys
import termios
import tty
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

AUDIO_EXTS = {".mp3", ".wav", ".flac", ".ogg", ".m4a", ".aac", ".wma"}
ROOT_DIR = Path(__file__).resolve().parent.parent


def find_player() -> str | None:
    for cmd in ("ffplay", "mpv"):
        if shutil.which(cmd):
            return cmd
    return None


def load_ini(ini_path: Path) -> dict:
    cfg = {
        "mode": "stream",
        "stream_url": "https://cordsfm.pages.dev/",
        "music_dir": ROOT_DIR / "music",
        "volume": 65,
        "shuffle": True,
        "auto_next": True,
    }
    if not ini_path.exists():
        return cfg

    parser = configparser.ConfigParser(inline_comment_prefixes=(";", "#"))
    parser.read(ini_path, encoding="utf-8")
    if "Radio" not in parser:
        return cfg

    sec = parser["Radio"]
    raw_mode = sec.get("Mode", "stream").strip().lower()
    cfg["mode"] = "mp3" if raw_mode in ("mp3", "local") else "stream"
    cfg["stream_url"] = sec.get("StreamUrl", cfg["stream_url"]).strip()

    raw_music = sec.get("MusicDir", "").strip().replace("\\", "/")
    if raw_music:
        p = Path(raw_music)
        cfg["music_dir"] = p if p.is_absolute() else (ini_path.parent / p)

    cfg["volume"] = max(0, min(100, sec.getint("Volume", fallback=65)))
    cfg["shuffle"] = sec.getint("Shuffle", fallback=1) != 0
    cfg["auto_next"] = sec.getint("AutoNext", fallback=1) != 0
    return cfg


def resolve_stream_url(url: str) -> str:
    if not url:
        return ""
    lower = url.lower().split("?", 1)[0]
    if lower.endswith((".mp3", ".aac", ".ogg", ".m3u8", ".flac", ".m4a", ".wav")):
        return url

    print(f"[CordsFM] Проверяю поток: {url}")
    req = urllib.request.Request(url, headers={"User-Agent": "CordsFMRadio/2.0 (Linux)"})
    try:
        with urllib.request.urlopen(req, timeout=8) as resp:
            ctype = (resp.headers.get("Content-Type") or "").lower()
            if any(t in ctype for t in ("audio/", "application/ogg", "mpegurl")):
                return url
            body = resp.read(256 * 1024).decode("utf-8", errors="ignore")
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        print(f"[CordsFM] Не удалось прочитать метаданные ({exc}), пробую URL напрямую.")
        return url

    # .m3u / .pls
    if lower.endswith((".m3u", ".pls")) or "x-mpegurl" in ctype or "scpls" in ctype:
        for line in body.splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            if line.lower().startswith("file") and "=" in line:
                return urllib.parse.urljoin(url, line.split("=", 1)[1].strip())
            if line.startswith(("http://", "https://")):
                return line

    # HTML <audio src="..."> or JSON stream URL
    patterns = [
        r'<(?:audio|source)[^>]+src=["\']([^"\']+)["\']',
        r'"(?:stream|streamUrl|audio|audioUrl|mp3|src|url)"\s*:\s*"([^"]+\.(?:mp3|aac|ogg|m3u8|flac|m4a)(?:\?[^"]*)?)"',
        r'(https?://[^\s"\'<>]+\.(?:mp3|aac|ogg|m3u8|flac|m4a)(?:\?[^\s"\'<>]*)?)',
    ]
    for pat in patterns:
        m = re.search(pat, body, re.IGNORECASE)
        if m:
            found = urllib.parse.urljoin(url, m.group(1))
            print(f"[CordsFM] Найден поток: {found}")
            return found

    print("[CordsFM] Прямая ссылка на аудио не найдена — укажи StreamUrl вручную в CordsFMRadio.ini.")
    return url


def scan_music(music_dir: Path, shuffle: bool) -> list[Path]:
    music_dir.mkdir(parents=True, exist_ok=True)
    tracks = [p for p in music_dir.rglob("*") if p.is_file() and p.suffix.lower() in AUDIO_EXTS]
    if shuffle:
        random.shuffle(tracks)
    else:
        tracks.sort()
    return tracks


class RadioApp:
    def __init__(self, ini_path: Path, player_cmd: str, override_mode: str | None = None,
                 override_music: str | None = None, override_volume: int | None = None):
        self.ini_path = ini_path
        self.player_cmd = player_cmd
        self.override_mode = override_mode
        self.override_music = override_music
        self.override_volume = override_volume

        self.proc: subprocess.Popen | None = None
        self.tracks: list[Path] = []
        self.index = 0
        self.playing = False
        self.cfg: dict = {}
        self.reload()

    def reload(self) -> None:
        self.cfg = load_ini(self.ini_path)
        if self.override_mode:
            self.cfg["mode"] = self.override_mode
        if self.override_music:
            self.cfg["music_dir"] = Path(self.override_music).expanduser()
        if self.override_volume is not None:
            self.cfg["volume"] = max(0, min(100, self.override_volume))

        self.tracks = scan_music(self.cfg["music_dir"], self.cfg["shuffle"])
        self.index = 0
        print(
            f"[CordsFM] Режим: {self.cfg['mode']} | "
            f"Громкость: {self.cfg['volume']}% | "
            f"Треков в {self.cfg['music_dir']}: {len(self.tracks)}"
        )

    def stop_proc(self) -> None:
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.proc = None
        self.playing = False

    def spawn(self, target: str) -> None:
        self.stop_proc()
        vol = self.cfg["volume"]
        if self.player_cmd == "ffplay":
            cmd = [
                "ffplay", "-nodisp", "-autoexit", "-loglevel", "warning",
                "-volume", str(vol), target,
            ]
        else:
            cmd = ["mpv", "--no-video", f"--volume={vol}", "--really-quiet", target]

        self.proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.playing = True

    def play_current(self) -> None:
        if self.cfg["mode"] == "stream":
            target = resolve_stream_url(self.cfg["stream_url"])
            if not target:
                print("[CordsFM] StreamUrl пустой.")
                return
            print(f"[CordsFM] ▶ Поток: {target}")
            self.spawn(target)
        else:
            if not self.tracks:
                print(f"[CordsFM] В папке {self.cfg['music_dir']} нет MP3/аудио файлов.")
                return
            track = self.tracks[self.index]
            print(f"[CordsFM] ▶ [{self.index + 1}/{len(self.tracks)}] {track.name}")
            self.spawn(str(track))

    def next_track(self) -> None:
        if self.cfg["mode"] != "mp3" or not self.tracks:
            return
        self.index = (self.index + 1) % len(self.tracks)
        self.play_current()

    def prev_track(self) -> None:
        if self.cfg["mode"] != "mp3" or not self.tracks:
            return
        self.index = (self.index - 1) % len(self.tracks)
        self.play_current()

    def adjust_volume(self, delta: int) -> None:
        self.cfg["volume"] = max(0, min(100, self.cfg["volume"] + delta))
        print(f"[CordsFM] Громкость: {self.cfg['volume']}%")
        if self.playing:
            self.play_current()

    def run(self, auto_play: bool = False) -> None:
        print(
            "\n=== CordsFMRadio (Linux / " + self.player_cmd + ") ===\n"
            "  [p / Space] Вкл / Выкл радио\n"
            "  [m]         Переключить Stream <-> MP3\n"
            "  [n] / [b]   Следующий / предыдущий трек\n"
            "  [+] / [-]   Громкость ±5%\n"
            "  [r]         Перезагрузить конфиг и папку music/\n"
            "  [q]         Выход\n"
        )
        if auto_play:
            self.play_current()

        if not sys.stdin.isatty():
            if not auto_play:
                self.play_current()
            try:
                while self.proc and self.proc.poll() is None:
                    self.proc.wait(timeout=1)
            except KeyboardInterrupt:
                pass
            finally:
                self.stop_proc()
            return

        fd = sys.stdin.fileno()
        old_attrs = termios.tcgetattr(fd)
        try:
            tty.setcbreak(fd)
            while True:
                if self.playing and self.proc and self.proc.poll() is not None:
                    if self.cfg["mode"] == "mp3" and self.cfg["auto_next"] and self.tracks:
                        self.next_track()
                    else:
                        self.playing = False

                ready, _, _ = select.select([sys.stdin], [], [], 0.25)
                if not ready:
                    continue
                ch = sys.stdin.read(1).lower()
                if ch == "q":
                    break
                elif ch in ("p", " "):
                    if self.playing:
                        print("[CordsFM] ⏸ Остановлено")
                        self.stop_proc()
                    else:
                        self.play_current()
                elif ch == "m":
                    self.cfg["mode"] = "mp3" if self.cfg["mode"] == "stream" else "stream"
                    print(f"[CordsFM] Режим -> {self.cfg['mode']}")
                    if self.playing:
                        self.play_current()
                elif ch == "n":
                    self.next_track()
                elif ch == "b":
                    self.prev_track()
                elif ch in ("+", "="):
                    self.adjust_volume(+5)
                elif ch == "-":
                    self.adjust_volume(-5)
                elif ch == "r":
                    was_playing = self.playing
                    self.reload()
                    if was_playing:
                        self.play_current()
        except KeyboardInterrupt:
            pass
        finally:
            termios.tcsetattr(fd, termios.TCSADRAIN, old_attrs)
            self.stop_proc()
            print("\n[CordsFM] Выход.")


def main() -> int:
    parser = argparse.ArgumentParser(description="CordsFMRadio Linux companion")
    parser.add_argument(
        "--ini",
        type=Path,
        default=ROOT_DIR / "config" / "CordsFMRadio.ini",
        help="Путь к CordsFMRadio.ini",
    )
    parser.add_argument("--mode", choices=("stream", "mp3"), help="Переопределить режим запуска")
    parser.add_argument("--music", help="Путь к папке с MP3")
    parser.add_argument("--volume", type=int, help="Громкость 0..100")
    parser.add_argument("--play", action="store_true", help="Сразу начать воспроизведение")
    args = parser.parse_args()

    player = find_player()
    if not player:
        print("[ERROR] Не найден ffplay или mpv. Установи: sudo pacman -S ffmpeg  (или apt install ffmpeg)")
        return 1

    app = RadioApp(
        ini_path=args.ini,
        player_cmd=player,
        override_mode=args.mode,
        override_music=args.music,
        override_volume=args.volume,
    )
    app.run(auto_play=args.play)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
