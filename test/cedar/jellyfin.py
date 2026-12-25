# A pretended Jellyfin server for sim.sh: one library with two episodes, whose credits start at 2 s. The first has a
# subtitle file; for the second it doesn't say how to play it. jellyfin.py FILM
import json, os, re, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
FILM = sys.argv[1]
second = False
def ep(n): return dict(Id=f"e{n}", Name=f"Episode {n}", Type="Episode", SeriesName="S", SeriesId="s", IndexNumber=n, ParentIndexNumber=1, RunTimeTicks=20 * 10**7)
class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send(self, code, body, **h):
        self.send_response(code); self.send_header("Content-Length", str(len(body)))
        for k, v in h.items(): self.send_header(k.replace("_", "-"), v)
        self.end_headers(); self.wfile.write(body)
    def do_GET(self):
        p = self.path
        if "/stream" in p:
            size = os.path.getsize(FILM); m = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range", "")); a = int(m[1]) if m else 0
            with open(FILM, "rb") as f: f.seek(a); body = f.read()
            return self.send(206 if m else 200, body, Accept_Ranges="bytes", Content_Range=f"bytes {a}-{size - 1}/{size}")
        if "/sub.srt" in p:
            print("SIM BUG: the first film's subtitles with the second" if second else "SIM: subtitles of the first film", flush=True)
            return self.send(200, b"1\n00:00:00,000 --> 00:00:09,000\nhello\n")
        items = []
        if p.endswith("/Views"): items = [dict(Id="v", Name="Shows", Type="CollectionFolder", IsFolder=True)]
        elif "MediaSegments" in p: items = [dict(Type="Outro", StartTicks=2 * 10**7, EndTicks=20 * 10**7)]
        elif "/Episodes" in p or "ParentId=v" in p: items = [ep(1), ep(2)]
        elif "Images" in p: return self.send(404, b"")
        self.send(200, json.dumps(dict(Items=items)).encode())
    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length") or 0))
        global second
        if "/e2/PlaybackInfo" in self.path: second = True; return self.send(500, b"")
        sub = dict(Type="Subtitle", DeliveryMethod="External", DeliveryUrl="/sub.srt", Language="eng")
        self.send(200, json.dumps(dict(PlaySessionId="p", MediaSources=[dict(Id="e1", SupportsDirectPlay=True, MediaStreams=[sub])])).encode())
ThreadingHTTPServer(("127.0.0.1", 8096), H).serve_forever()
