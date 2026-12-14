"""Tests with Spotify mocked. Run: pip install -r requirements.txt pytest && pytest"""
import base64
import io
import json
import os
import tempfile

import httpx
import pytest
from PIL import Image

os.environ.update(SPOTIFY_CLIENT_ID="cid", SPOTIFY_CLIENT_SECRET="csecret", API_KEY="k" * 40,
                  ADMIN_PASSWORD="p" * 20, DATA_DIR=tempfile.mkdtemp())
import app as server  # noqa: E402
from fastapi.testclient import TestClient  # noqa: E402

KEY = {"Authorization": "Bearer " + "k" * 40}
ADMIN = {"Authorization": "Basic " + base64.b64encode(b"admin:" + b"p" * 20).decode()}
COVER = "ab67616d0000b273" + "0" * 24

spotify = {}  # path -> httpx.Response returned by the fake Spotify


def fake_spotify(request: httpx.Request) -> httpx.Response:
    if request.url.path == "/api/token":
        return httpx.Response(200, json={"access_token": "at", "expires_in": 3600, "refresh_token": "rt2"})
    return spotify[request.url.path]


@pytest.fixture(autouse=True)
def fresh():
    server.http = httpx.Client(transport=httpx.MockTransport(fake_spotify))
    server.TOKEN_FILE.unlink(missing_ok=True)
    server.access_token.update(value="", expires=0)
    server.cache.update(at=0, body={})
    server.failures.clear()
    server.blocked_until.clear()
    server.recent_failures.clear()
    server.resized_cover.cache_clear()
    server.queue_cache.update(key="", next=None)
    server.search_cover.cache_clear()
    spotify.clear()
    return TestClient(server.app)


def connect():
    server.TOKEN_FILE.write_text(json.dumps({"refresh_token": "rt"}))


def test_unknown_routes_and_methods_are_404(fresh):
    for r in (fresh.get("/"), fresh.get("/docs"), fresh.get("/openapi.json"), fresh.post("/now-playing", headers=KEY)):
        assert r.status_code == 404


def test_api_key_required_and_brute_force_blocked(fresh):
    assert fresh.get("/now-playing").status_code == 401
    ip = {"CF-Connecting-IP": "1.2.3.4"}
    for _ in range(server.MAX_FAILURES):
        assert fresh.get("/now-playing", headers={**ip, "Authorization": "Bearer nope"}).status_code == 401
    assert fresh.get("/now-playing", headers={**ip, **KEY}).status_code == 429  # blocked even with the right key
    assert fresh.get("/now-playing", headers={"CF-Connecting-IP": "5.6.7.8", **KEY}).status_code == 200


def test_forged_ips_hit_the_global_limit(fresh):
    for i in range(server.GLOBAL_MAX_FAILURES * 3):  # a new forged CF-Connecting-IP value every time
        fresh.get("/now-playing", headers={"CF-Connecting-IP": f"10.0.{i // 256}.{i % 256}"})
    assert len(server.failures) + len(server.blocked_until) <= server.GLOBAL_MAX_FAILURES
    other = {"CF-Connecting-IP": "9.9.9.9"}
    assert fresh.get("/now-playing", headers={**other, "Authorization": "Bearer nope"}).status_code == 429
    assert fresh.get("/now-playing", headers={**other, **KEY}).status_code == 200  # the display is never locked out
    assert fresh.get("/login", headers={**other, **ADMIN}, follow_redirects=False).status_code == 429  # admin: fail closed


def test_tracked_ip_tables_are_capped(fresh):
    for i in range(server.MAX_TRACKED_IPS + 50):
        server.record_failure(f"ip{i}")
    assert len(server.failures) == server.MAX_TRACKED_IPS


def test_reauth_when_never_connected(fresh):
    r = fresh.get("/now-playing", headers=KEY)
    assert r.json() == {"state": "reauth", "source": "spotify"}
    assert r.headers["cache-control"] == "no-store"


def test_reauth_when_refresh_token_rejected(fresh):
    connect()
    server.http = httpx.Client(transport=httpx.MockTransport(lambda req: httpx.Response(400, json={"error": "invalid_grant"})))
    assert fresh.get("/now-playing", headers=KEY).json()["state"] == "reauth"


def test_playing_track(fresh):
    connect()
    spotify["/v1/me/player/currently-playing"] = httpx.Response(200, json={
        "is_playing": True, "progress_ms": 1000,
        "item": {"type": "track", "name": "Formidable", "duration_ms": 214000,
                 "artists": [{"name": "Stromae"}, {"name": "Guest"}],
                 "album": {"name": "Racine carrée", "images": [{"url": f"https://i.scdn.co/image/{COVER}"}]}}})
    body = fresh.get("/now-playing", headers=KEY).json()
    assert body["title"] == "Formidable" and body["artist"] == "Stromae, Guest" and body["cover_id"] == COVER
    assert body["state"] == "playing" and body["is_playing"] and 1000 <= body["progress_ms"] < 2000
    assert json.loads(server.TOKEN_FILE.read_text())["refresh_token"] == "rt2"  # rotated token saved
    assert body["next"] is None  # no queue endpoint mocked: best effort, no error


def test_next_track_from_queue(fresh):
    connect()
    track = {"type": "track", "id": "t1", "name": "Formidable", "duration_ms": 214000, "artists": [{"name": "Stromae"}],
             "album": {"name": "Racine carrée", "images": []}}
    spotify["/v1/me/player/currently-playing"] = httpx.Response(200, json={"is_playing": True, "progress_ms": 1000, "item": track})
    spotify["/v1/me/player/queue"] = httpx.Response(200, json={"queue": [
        {**track, "id": "t2", "name": "Papaoutai", "album": {"name": "Racine carrée",
                                                            "images": [{"url": f"https://i.scdn.co/image/{COVER}"}]}}]})
    spotify[f"/image/{COVER}"] = httpx.Response(404)  # cover warming fails quietly
    nxt = fresh.get("/now-playing", headers=KEY).json()["next"]
    assert nxt == {"title": "Papaoutai", "artist": "Stromae", "album": "Racine carrée", "duration_ms": 214000, "cover_id": COVER}


def test_idle(fresh):
    connect()
    spotify["/v1/me/player/currently-playing"] = httpx.Response(204)
    assert fresh.get("/now-playing", headers=KEY).json()["state"] == "idle"


def test_cover_resized_baseline_jpeg(fresh):
    big = io.BytesIO()
    Image.new("RGB", (640, 640), "red").save(big, "JPEG", progressive=True)
    spotify[f"/image/{COVER}"] = httpx.Response(200, content=big.getvalue())
    assert fresh.get(f"/cover/{COVER}.jpg").status_code == 401
    assert fresh.get("/cover/../../etc.jpg", headers=KEY).status_code == 404
    assert fresh.get("/cover/" + "z" * 40 + ".jpg", headers=KEY).status_code == 404
    r = fresh.get(f"/cover/{COVER}.jpg", headers=KEY)
    img = Image.open(io.BytesIO(r.content))
    assert img.size == (server.COVER_SIZE, server.COVER_SIZE) and "progressive" not in img.info


def test_login_flow_checks_password_and_state(fresh):
    r = fresh.get("/login", follow_redirects=False)
    assert r.status_code == 401 and "Basic" in r.headers["www-authenticate"]
    r = fresh.get("/login", headers=ADMIN, follow_redirects=False)
    assert r.status_code == 307 and "accounts.spotify.com/authorize" in r.headers["location"]
    state = httpx.URL(r.headers["location"]).params["state"]
    assert fresh.get("/callback", params={"state": "forged", "code": "c"}, headers=ADMIN).status_code == 400
    assert fresh.get("/callback", params={"state": state, "code": "c"}).status_code == 401
    assert fresh.get("/callback", params={"state": state, "code": "c"}, headers=ADMIN).status_code == 200
    assert server.TOKEN_FILE.exists()
    assert fresh.get("/callback", params={"state": state, "code": "c"}, headers=ADMIN).status_code == 400  # single use


def test_cover_search(fresh):
    params = {"artist": "Кино", "title": "Группа крови"}
    assert fresh.get("/cover-search.jpg", params=params).status_code == 401
    assert fresh.get("/cover-search.jpg", params=params, headers=KEY).status_code == 404  # not connected to Spotify
    connect()
    queries = []

    def search(request):
        queries.append(request.url.params["q"])
        items = [] if len(queries) == 1 else [{"type": "track", "name": "Группа крови", "duration_ms": 1, "artists": [],
                                               "album": {"name": "a", "images": [{"url": f"https://i.scdn.co/image/{COVER}"}]}}]
        return httpx.Response(200, json={"tracks": {"items": items}})

    jpeg = io.BytesIO()
    Image.new("RGB", (300, 300), "blue").save(jpeg, "JPEG")
    spotify[f"/image/{COVER}"] = httpx.Response(200, content=jpeg.getvalue())
    server.http = httpx.Client(transport=httpx.MockTransport(
        lambda req: search(req) if req.url.path == "/v1/search" else fake_spotify(req)))
    r = fresh.get("/cover-search.jpg", params=params, headers=KEY)
    assert r.status_code == 200 and Image.open(io.BytesIO(r.content)).size == (server.COVER_SIZE, server.COVER_SIZE)
    assert queries == ['track:"Группа крови" artist:"Кино"', "Группа крови Кино"]  # exact first, then loose
