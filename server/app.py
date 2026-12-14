"""Now Playing server: reads the user's Spotify playback for the ESP32 display.

Routes:
  GET /now-playing        compact JSON for the display (Bearer API key)
  GET /cover/{id}.jpg     album art resized for the display, baseline JPEG (Bearer API key)
  GET /cover-search.jpg   cover for an artist and title, for Apple Music mode (Bearer API key)
  GET /login, /callback   Spotify OAuth, protected by the admin password (HTTP Basic)
Anything else answers 404.
"""
import base64
import hmac
import io
import json
import os
import re
import secrets
import threading
import time
from collections import OrderedDict, deque
from functools import lru_cache
from pathlib import Path
from urllib.parse import urlencode

import httpx
from fastapi import FastAPI, HTTPException, Request
from fastapi.responses import HTMLResponse, JSONResponse, RedirectResponse, Response
from PIL import Image
from starlette.exceptions import HTTPException as StarletteHTTPException

CLIENT_ID = os.environ["SPOTIFY_CLIENT_ID"]
CLIENT_SECRET = os.environ["SPOTIFY_CLIENT_SECRET"]
API_KEY = os.environ["API_KEY"]
ADMIN_PASSWORD = os.environ["ADMIN_PASSWORD"]
PUBLIC_URL = os.environ.get("PUBLIC_URL", "https://music.grdr.fr").rstrip("/")
DATA_DIR = Path(os.environ.get("DATA_DIR", "/data"))

REDIRECT_URI = f"{PUBLIC_URL}/callback"
SCOPES = "user-read-currently-playing user-read-playback-state"
TOKEN_FILE = DATA_DIR / "spotify_token.json"
COVER_SIZE = 136  # pixels, matches COVER in firmware/src/ui.cpp
CACHE_SECONDS = 2.5
NEXT_REFRESH_MS = 20000  # re-read the queue this close to the end, in case it changed
MAX_FAILURES, FAILURE_WINDOW, BLOCK_SECONDS = 10, 15 * 60, 15 * 60  # per client IP
GLOBAL_MAX_FAILURES = 100  # all IPs together, per FAILURE_WINDOW
COVER_ID = re.compile(r"[0-9a-f]{40}")  # Spotify image ids, as in https://i.scdn.co/image/<id>

assert len(API_KEY) >= 32, "API_KEY must be long and random (see README)"
assert len(ADMIN_PASSWORD) >= 16, "ADMIN_PASSWORD must be at least 16 characters (see README)"

app = FastAPI(docs_url=None, redoc_url=None, openapi_url=None)
http = httpx.Client(timeout=10)


# ---------- brute-force protection ----------

# In memory, reset on restart. Per-IP tables are size-capped LRUs: forged IPs (see client_ip) cannot exhaust memory.
# They also make per-IP limits useless, so a global limit applies too: past GLOBAL_MAX_FAILURES failures in the
# window, wrong API keys get 429. A valid API key still passes, so nobody can lock the display out; the 200/429
# difference this reveals is harmless against a generated 48-byte key. The admin password may be human-chosen,
# so it gets no such exemption: /login refuses everything during a flood (it is used twice a year).
MAX_TRACKED_IPS = 1000
failures: OrderedDict[str, list[float]] = OrderedDict()  # client IP -> times of recent auth failures
blocked_until: OrderedDict[str, float] = OrderedDict()
recent_failures: deque[float] = deque()  # every IP


def client_ip(request: Request) -> str:
    # Cloudflare overwrites this header with the real client IP. It can only be forged if Traefik is also
    # reachable without the tunnel (README: "Sécurité"); the global limit below still holds in that case.
    return request.headers.get("cf-connecting-ip") or (request.client.host if request.client else "?")


def remember(table: OrderedDict, ip: str, value) -> None:
    table[ip] = value
    table.move_to_end(ip)
    if len(table) > MAX_TRACKED_IPS:
        table.popitem(last=False)


def check_attempt(ip: str, valid: bool, exempt_valid: bool) -> None:
    """Raises 429 if this attempt is refused by the limits; otherwise records it when the credentials are wrong."""
    now = time.time()
    while recent_failures and now - recent_failures[0] > FAILURE_WINDOW:
        recent_failures.popleft()
    flooded = len(recent_failures) >= GLOBAL_MAX_FAILURES and not (valid and exempt_valid)
    if blocked_until.get(ip, 0) > now or flooded:
        raise HTTPException(429, "Too many failed attempts, try again later")
    if not valid:
        record_failure(ip)


def record_failure(ip: str) -> None:
    now = time.time()
    recent_failures.append(now)
    recent = [t for t in failures.get(ip, []) if now - t < FAILURE_WINDOW] + [now]
    if len(recent) >= MAX_FAILURES:
        failures.pop(ip, None)
        remember(blocked_until, ip, now + BLOCK_SECONDS)
    else:
        remember(failures, ip, recent)


def same(a: str, b: str) -> bool:
    return hmac.compare_digest(a.encode(), b.encode())


def require_api_key(request: Request) -> None:
    scheme, _, key = request.headers.get("authorization", "").partition(" ")
    valid = scheme.lower() == "bearer" and same(key, API_KEY)
    check_attempt(client_ip(request), valid, exempt_valid=True)
    if not valid:
        raise HTTPException(401, "Invalid API key")


def require_admin(request: Request) -> None:
    scheme, _, encoded = request.headers.get("authorization", "").partition(" ")
    try:
        _, _, password = base64.b64decode(encoded).decode().partition(":")
    except ValueError:
        password = ""
    valid = scheme.lower() == "basic" and same(password, ADMIN_PASSWORD)
    if scheme:  # a browser's first request carries no credentials: not an attempt yet
        check_attempt(client_ip(request), valid, exempt_valid=False)
    if not valid:
        raise HTTPException(401, "Admin password required", {"WWW-Authenticate": 'Basic realm="now-playing"'})


# ---------- Spotify tokens ----------

class ReauthNeeded(Exception):
    pass


access_token = {"value": "", "expires": 0.0}


def spotify_token_request(data: dict) -> dict:
    r = http.post("https://accounts.spotify.com/api/token", data=data, auth=(CLIENT_ID, CLIENT_SECRET))
    if r.status_code == 400:  # invalid_grant: refresh token revoked or expired
        raise ReauthNeeded()
    r.raise_for_status()
    return r.json()


def save_tokens(tokens: dict) -> None:
    access_token.update(value=tokens["access_token"], expires=time.time() + tokens["expires_in"] - 60)
    if "refresh_token" in tokens:  # Spotify sometimes rotates it
        DATA_DIR.mkdir(parents=True, exist_ok=True)
        tmp = TOKEN_FILE.with_suffix(".tmp")
        tmp.write_text(json.dumps({"refresh_token": tokens["refresh_token"], "saved_at": int(time.time())}))
        tmp.replace(TOKEN_FILE)  # atomic: a crash never leaves a half-written token


def get_access_token() -> str:
    if access_token["value"] and access_token["expires"] > time.time():
        return access_token["value"]
    if not TOKEN_FILE.exists():
        raise ReauthNeeded()
    refresh = json.loads(TOKEN_FILE.read_text())["refresh_token"]
    save_tokens(spotify_token_request({"grant_type": "refresh_token", "refresh_token": refresh}))
    return access_token["value"]


# ---------- display API ----------

cache = {"at": 0.0, "body": {}}
queue_cache = {"key": "", "next": None}


def describe(item: dict) -> dict:
    """Title, artist, album, duration and cover id of a track or podcast episode."""
    if item["type"] == "episode":
        artist = album = item["show"]["name"]
        images = item["images"] or item["show"]["images"]
    else:
        artist = ", ".join(a["name"] for a in item["artists"])
        album, images = item["album"]["name"], item["album"]["images"]
    cover = next((m.group(0) for i in images if (m := COVER_ID.search(i["url"]))), "")
    return {"title": item["name"], "artist": artist, "album": album, "duration_ms": item["duration_ms"], "cover_id": cover}


def warm_cover(cover_id: str) -> None:
    try:
        resized_cover(cover_id)
    except Exception:  # best effort: the display downloads it later anyway
        pass


def next_track(token: str, current: dict) -> dict | None:
    """What plays next, so the display can prefetch its cover and switch at once. Best effort."""
    near_end = current["progress_ms"] > current["duration_ms"] - NEXT_REFRESH_MS
    key = f'{current["id"]}:{near_end}'  # at most two queue reads per track
    if queue_cache["key"] != key:
        nxt = None
        try:
            r = http.get("https://api.spotify.com/v1/me/player/queue", headers={"Authorization": f"Bearer {token}"})
            if r.status_code == 200 and (queue := r.json().get("queue")):
                nxt = describe(queue[0])
                if nxt["cover_id"]:
                    threading.Thread(target=warm_cover, args=(nxt["cover_id"],), daemon=True).start()
        except (httpx.HTTPError, KeyError, ValueError):
            pass
        queue_cache.update(key=key, next=nxt)
    return queue_cache["next"]


def read_playback() -> dict:
    try:
        token = get_access_token()
    except ReauthNeeded:
        return {"state": "reauth", "source": "spotify"}
    r = http.get("https://api.spotify.com/v1/me/player/currently-playing",
                 params={"additional_types": "episode"}, headers={"Authorization": f"Bearer {token}"})
    if r.status_code == 401:  # token revoked early: retry once with a fresh one next time
        access_token["value"] = ""
        r.raise_for_status()
    if r.status_code == 204 or not r.content:
        return {"state": "idle", "source": "spotify"}
    r.raise_for_status()
    data = r.json()
    if not (item := data.get("item")):  # e.g. an ad, or a local file without metadata
        return {"state": "idle", "source": "spotify"}
    body = {"state": "playing", "source": "spotify", "is_playing": data["is_playing"],
            "progress_ms": data.get("progress_ms") or 0, **describe(item)}
    body["next"] = next_track(token, {**body, "id": item.get("id") or item["name"]})
    return body


@app.get("/now-playing")
def now_playing(request: Request):
    require_api_key(request)
    cached, age_ms = cache["body"], (time.time() - cache["at"]) * 1000
    ended = cached.get("state") == "playing" and cached["is_playing"] and \
        cached["progress_ms"] + age_ms >= cached["duration_ms"]  # the display is waiting for the next track
    if age_ms > CACHE_SECONDS * 1000 or ended:
        try:
            body = read_playback()
        except httpx.HTTPError:
            raise HTTPException(502, "Spotify unreachable")
        cache.update(at=time.time(), body=body)
    body = dict(cache["body"])
    if body.get("state") == "playing" and body["is_playing"]:  # account for the time spent in cache
        body["progress_ms"] = min(body["progress_ms"] + int((time.time() - cache["at"]) * 1000), body["duration_ms"])
    return JSONResponse(body, headers={"Cache-Control": "no-store"})


@lru_cache(maxsize=64)
def resized_cover(cover_id: str) -> bytes:
    r = http.get(f"https://i.scdn.co/image/{cover_id}")
    r.raise_for_status()
    img = Image.open(io.BytesIO(r.content)).convert("RGB")
    img = img.resize((COVER_SIZE, COVER_SIZE), Image.Resampling.LANCZOS)
    out = io.BytesIO()
    img.save(out, "JPEG", quality=85, progressive=False, optimize=True)  # the ESP32 decoder needs baseline
    return out.getvalue()


@lru_cache(maxsize=256)
def search_cover(artist: str, title: str) -> str:
    """Cover id of the best Spotify match, "" if none. Apple Music (AMS) sends no artwork, only text."""
    headers = {"Authorization": f"Bearer {get_access_token()}"}
    for query in (f'track:"{title}" artist:"{artist}"', f"{title} {artist}"):  # exact fields first, then loose
        r = http.get("https://api.spotify.com/v1/search", params={"q": query, "type": "track", "limit": 1},
                     headers=headers)
        r.raise_for_status()
        if items := r.json()["tracks"]["items"]:
            return describe(items[0])["cover_id"]
    return ""


@app.get("/cover-search.jpg")
def cover_search(request: Request, artist: str = "", title: str = ""):
    """Search and image in one request: each round trip from the display costs a few hundred ms."""
    require_api_key(request)
    if not title or len(artist) > 200 or len(title) > 200:
        raise HTTPException(404)
    try:
        cover_id = search_cover(artist.strip(), title.strip())
        data = resized_cover(cover_id) if cover_id else b""
    except ReauthNeeded:
        data = b""
    except (httpx.HTTPError, KeyError, ValueError):
        raise HTTPException(502, "Spotify search failed")
    if not data:
        raise HTTPException(404, "No cover found")
    return Response(data, media_type="image/jpeg", headers={"Cache-Control": "no-store"})


@app.get("/cover/{cover_id}.jpg")
def cover(cover_id: str, request: Request):
    require_api_key(request)
    if not COVER_ID.fullmatch(cover_id):
        raise HTTPException(404)
    try:
        data = resized_cover(cover_id)
    except httpx.HTTPError:
        raise HTTPException(502, "Cover unavailable")
    return Response(data, media_type="image/jpeg", headers={"Cache-Control": "private, max-age=31536000, immutable"})


# ---------- admin: Spotify login ----------

pending_states: dict[str, float] = {}  # OAuth state -> expiry


@app.get("/login")
def login(request: Request):
    require_admin(request)
    now = time.time()
    for s in [s for s, exp in pending_states.items() if exp < now]:
        del pending_states[s]
    state = secrets.token_urlsafe(32)
    pending_states[state] = now + 600
    query = urlencode({"response_type": "code", "client_id": CLIENT_ID, "scope": SCOPES,
                       "redirect_uri": REDIRECT_URI, "state": state})
    return RedirectResponse(f"https://accounts.spotify.com/authorize?{query}")


@app.get("/callback")
def callback(request: Request, state: str = "", code: str = "", error: str = ""):
    require_admin(request)
    if pending_states.pop(state, 0) < time.time():
        raise HTTPException(400, "Invalid or expired state, start again from /login")
    if error or not code:
        raise HTTPException(400, f"Spotify refused: {error or 'no code'}")
    try:
        save_tokens(spotify_token_request({"grant_type": "authorization_code", "code": code,
                                           "redirect_uri": REDIRECT_URI}))
    except (ReauthNeeded, httpx.HTTPError):
        raise HTTPException(502, "Could not exchange the code with Spotify, start again from /login")
    cache["at"] = 0
    return HTMLResponse("<p>Spotify connected. You can close this page.</p>")


@app.exception_handler(StarletteHTTPException)
def http_error(request: Request, exc: StarletteHTTPException):
    if exc.status_code == 405:  # wrong method on a known route: answer like any unknown route
        exc = StarletteHTTPException(404)
    return JSONResponse({"detail": exc.detail}, exc.status_code, headers=getattr(exc, "headers", None))
