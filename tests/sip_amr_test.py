#!/usr/bin/env python3
"""AMR/AMR-WB/EVS negotiation and media test against a running Asterisk, as a PJSIP endpoint.
Environment: AMR_TEST_HOST (Asterisk IP, also the local bind address), AMR_TEST_USER (endpoint/auth user),
AMR_TEST_PASSWORD (or AMR_TEST_AUTH_SECTION, read from /etc/asterisk/pjsip.conf), AMR_TEST_PORT (5060),
AMR_TEST_RING (seconds to wait while ringing, 5), AMR_TEST_RX (file: record received RTP while sending),
AMR_TEST_BURST (packets dropped in a row every <drop> packets, 1), AMR_TEST_DROP_UNTIL (packet index: no drops from there), AMR_TEST_RR_LOSS (percent: send RTCP
receiver reports every 100 packets claiming this loss of the received stream), AMR_TEST_SDP_PTIME (a=ptime
in the offer, default: the send ptime), AMR_TEST_RX_TS (store the RTP timestamp instead of the index),
AMR_TEST_JITTER (ms: every packet is sent up to this much later than its slot, uniformly random - network jitter),
AMR_TEST_LOSS (percent: random packet loss instead of every n-th packet; AMR_TEST_SEED, default 1: the same pattern every run).
In-dialog re-INVITEs are answered with one of the offered codecs (488 if none is ours).
usage: sip_amr_test.py <exten> <variant: be|oa|crc|robust|il|all|both> [<pktfile|recv:FILE> <ptime ms> <drop every n-th packet (0=none)>]
The password is never printed."""
import hashlib, os, random, re, socket, struct, sys, time

EXT, VAR = sys.argv[1], sys.argv[2]
PKT = sys.argv[3] if len(sys.argv) > 3 else None
PTIME = int(sys.argv[4]) if PKT else 20
DROP = int(sys.argv[5]) if PKT else 0
JITTER = float(os.environ.get("AMR_TEST_JITTER", "0"))  # ms of random send delay per packet (network jitter)
BURST = int(os.environ.get("AMR_TEST_BURST", "1"))  # consecutive packets dropped every DROP packets
DROP_UNTIL = int(os.environ.get("AMR_TEST_DROP_UNTIL", "1000000000"))  # no more drops from this packet on
LOSS = float(os.environ.get("AMR_TEST_LOSS", "0"))  # random loss in percent (fixed seed: same pattern every run)
LOSSRNG = random.Random(int(os.environ.get("AMR_TEST_SEED", "1")))
USER = os.environ.get("AMR_TEST_USER", "amrtest")
HOST = os.environ.get("AMR_TEST_HOST", "127.0.0.1")
PORT = int(os.environ.get("AMR_TEST_PORT", "5060"))
PASSWORD = os.environ.get("AMR_TEST_PASSWORD")
if not PASSWORD:
    conf = open("/etc/asterisk/pjsip.conf").read()
    sec = conf.split("[%s]" % os.environ.get("AMR_TEST_AUTH_SECTION", "auth" + USER), 1)[1].split("\n[", 1)[0]
    PASSWORD = re.search(r"^\s*password\s*=\s*(\S+)", sec, re.M).group(1)
md5 = lambda x: hashlib.md5(x.encode()).hexdigest()

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((HOST, 0)); LPORT = s.getsockname()[1]; s.settimeout(0.05)
r = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); r.bind((HOST, 0)); RTP = r.getsockname()[1]
tag = "%08x" % random.getrandbits(32); cid = "%08x@amrtest" % random.getrandbits(32)
uri = "sip:%s@%s" % (EXT, HOST)

M = {"be": ("96 9", "a=rtpmap:96 AMR-WB/16000\r\n"),
     "oa": ("96 9", "a=rtpmap:96 AMR-WB/16000\r\na=fmtp:96 octet-align=1\r\n"),
     "crc": ("96 9", "a=rtpmap:96 AMR-WB/16000\r\na=fmtp:96 octet-align=1;crc=1\r\n"),
     "robust": ("96 9", "a=rtpmap:96 AMR-WB/16000\r\na=fmtp:96 octet-align=1;robust-sorting=1\r\n"),
     "il": ("96 9", "a=rtpmap:96 AMR-WB/16000\r\na=fmtp:96 octet-align=1;interleaving=12\r\n"),
     "all": ("96 9", "a=rtpmap:96 AMR-WB/16000\r\na=fmtp:96 octet-align=1;crc=1;robust-sorting=1;interleaving=12\r\n"),
     "evs": ("97 9", "a=rtpmap:97 EVS/16000\r\n"),
     "evshf": ("97 9", "a=rtpmap:97 EVS/16000\r\na=fmtp:97 hf-only=1\r\n"),
     "evsio": ("97 9", "a=rtpmap:97 EVS/16000\r\na=fmtp:97 evs-mode-switch=1\r\n"),
     "g722": ("9", ""),
     "pcma": ("8", "a=rtpmap:8 PCMA/8000\r\n"),
     "opus": ("111", "a=rtpmap:111 opus/48000/2\r\na=fmtp:111 useinbandfec=1\r\n"),
     "opusdtx": ("111", "a=rtpmap:111 opus/48000/2\r\na=fmtp:111 useinbandfec=1;usedtx=1\r\n"),
     "evspcma": ("97 8", "a=rtpmap:97 EVS/16000\r\na=rtpmap:8 PCMA/8000\r\n"),  # no G.722: codec_align quality floor
     "phone": ("97 96 9 8 0", "a=rtpmap:97 EVS/16000\r\na=rtpmap:96 AMR-WB/16000\r\na=rtpmap:8 PCMA/8000\r\na=rtpmap:0 PCMU/8000\r\n"),
     "evsrf": ("97 9", "a=rtpmap:97 EVS/16000\r\na=fmtp:97 br=13.2;bw=wb;ch-aw-recv=3\r\n"),
     "evsst": ("97 9", "a=rtpmap:97 EVS/16000\r\na=fmtp:97 ch-send=2\r\n"),
     "evswb13": ("97 9", "a=rtpmap:97 EVS/16000\r\na=fmtp:97 br=13.2;bw=wb\r\n"),
     "evsswb": ("97 9", "a=rtpmap:97 EVS/16000\r\na=fmtp:97 br=5.9-24.4;bw=nb-swb;max-red=0\r\n"),
     "both": ("96 97 9", "a=rtpmap:96 AMR-WB/16000\r\na=rtpmap:97 AMR-WB/16000\r\na=fmtp:97 octet-align=1\r\n")}[VAR]
SDP = ("v=0\r\no=- 1 1 IN IP4 {h}\r\ns=-\r\nc=IN IP4 {h}\r\nt=0 0\r\nm=audio {p} RTP/AVP {pts} 101\r\n{a}"
       "a=rtpmap:9 G722/8000\r\na=rtpmap:101 telephone-event/8000\r\na=ptime:{pt}\r\na=sendrecv\r\n").format(
    h=HOST, p=RTP, pts=M[0], a=M[1], pt=os.environ.get("AMR_TEST_SDP_PTIME", PTIME))

def send(m): s.sendto(m.encode(), (HOST, PORT))

def recv(t=5):
    end = time.time() + t
    while time.time() < end:
        s.settimeout(max(0.0005, min(0.05, end - time.time())))  # never block longer than asked (20 ms send pacing)
        try: d = s.recv(65535).decode(errors="replace")
        except socket.timeout: continue
        if d.startswith("SIP/2.0"): return d
        hdr = "\r\n".join(l for l in d.split("\r\n") if re.match(r"(Via|From|To|Call-ID|CSeq):", l, re.I))
        if d.startswith("INVITE "):
            body = d.split("\r\n\r\n", 1)[1] if "\r\n\r\n" in d else ""
            ours = [c for pt, c in re.findall(r"a=rtpmap:(\d+) ([^/\r]+)", SDP) if pt in M[0].split()]  # only offered payload types
            pick = next(((pt, c) for pt, c in re.findall(r"a=rtpmap:(\d+) ([^/\r]+)", body) if c in ours and c != "telephone-event"), None)
            if not pick:
                send("SIP/2.0 488 Not Acceptable Here\r\n%s\r\nContent-Length: 0\r\n\r\n" % hdr); continue
            rate = re.search(r"a=rtpmap:%s [^/]+/(\d+)" % pick[0], body).group(1)
            sdp = ("v=0\r\no=- 1 2 IN IP4 %s\r\ns=-\r\nc=IN IP4 %s\r\nt=0 0\r\nm=audio %d RTP/AVP %s\r\na=rtpmap:%s %s/%s\r\na=sendrecv\r\n"
                   % (HOST, HOST, RTP, pick[0], pick[0], pick[1], rate))
            print("re-INVITE -> %s" % pick[1])
            send("SIP/2.0 200 OK\r\n%s\r\nContact: <sip:%s@%s:%d>\r\nContent-Type: application/sdp\r\nContent-Length: %d\r\n\r\n%s"
                 % (hdr, USER, HOST, LPORT, len(sdp), sdp)); continue
        send("SIP/2.0 200 OK\r\n%s\r\nContent-Length: 0\r\n\r\n" % hdr)
    return None

def invite(cseq, extra=""):
    br = "z9hG4bK%08x" % random.getrandbits(32)
    send("INVITE %s SIP/2.0\r\nVia: SIP/2.0/UDP %s:%d;branch=%s;rport\r\nMax-Forwards: 70\r\nFrom: <sip:%s@%s>;tag=%s\r\n"
         "To: <%s>\r\nCall-ID: %s\r\nCSeq: %d INVITE\r\nContact: <sip:%s@%s:%d>\r\n%sContent-Type: application/sdp\r\n"
         "Content-Length: %d\r\n\r\n%s" % (uri, HOST, LPORT, br, USER, HOST, tag, uri, cid, cseq, USER, HOST, LPORT, extra, len(SDP), SDP))
    return br

def ack_err(resp, cseq, br):
    to = re.search(r"^To:\s*(.*)$", resp, re.M | re.I).group(1).strip()
    send("ACK %s SIP/2.0\r\nVia: SIP/2.0/UDP %s:%d;branch=%s;rport\r\nMax-Forwards: 70\r\nFrom: <sip:%s@%s>;tag=%s\r\n"
         "To: %s\r\nCall-ID: %s\r\nCSeq: %d ACK\r\nContent-Length: 0\r\n\r\n" % (uri, HOST, LPORT, br, USER, HOST, tag, to, cid, cseq))

def dialog(method, r200, cseq):
    hdr = r200.split("\r\n\r\n", 1)[0]
    to = re.search(r"^(?:To|t):\s*(.*)$", hdr, re.M | re.I).group(1).strip()
    ruri = re.search(r"^(?:Contact|m):[^<]*<([^>]+)>", hdr, re.M | re.I).group(1)
    rr = []
    for l in re.findall(r"^Record-Route:\s*(.*)$", hdr, re.M | re.I): rr += re.findall(r"<[^>]+>", l)
    route = "".join("Route: %s\r\n" % x for x in reversed(rr))
    send("%s %s SIP/2.0\r\nVia: SIP/2.0/UDP %s:%d;branch=z9hG4bK%08x;rport\r\nMax-Forwards: 70\r\n%sFrom: <sip:%s@%s>;tag=%s\r\n"
         "To: %s\r\nCall-ID: %s\r\nCSeq: %d %s\r\nContent-Length: 0\r\n\r\n" % (method, ruri, HOST, LPORT, random.getrandbits(32),
                                                                          route, USER, HOST, tag, to, cid, cseq, method))

br = invite(1); a = recv()
while a and a.split()[1] == "100": a = recv()
cseq = 1
if a and a.split()[1] in ("401", "407"):
    ack_err(a, 1, br)
    h = re.search(r'^(WWW|Proxy)-Authenticate:\s*Digest (.*)$', a, re.M | re.I)
    p = dict(re.findall(r'(\w+)="?([^",]*)"?', h.group(2)))
    ha1 = md5("%s:%s:%s" % (USER, p["realm"], PASSWORD)); ha2 = md5("INVITE:%s" % uri); cn = "%08x" % random.getrandbits(32)
    resp = md5("%s:%s:00000001:%s:auth:%s" % (ha1, p["nonce"], cn, ha2)) if "qop" in p else md5("%s:%s:%s" % (ha1, p["nonce"], ha2))
    q = ', qop=auth, nc=00000001, cnonce="%s"' % cn if "qop" in p else ""
    auth = '%s: Digest username="%s", realm="%s", nonce="%s", uri="%s", response="%s", algorithm=MD5%s\r\n' % (
        "Authorization" if h.group(1).lower() == "www" else "Proxy-Authorization", USER, p["realm"], p["nonce"], uri, resp, q)
    cseq = 2; br = invite(2, auth); a = recv()
while a and a.split()[1].startswith("1"): a = recv(float(os.environ.get("AMR_TEST_RING", "5")))
if not a or a.split()[1] != "200":
    print("call result:", a.split("\r\n")[0] if a else "timeout")
    if a: ack_err(a, cseq, br)
    sys.exit(1)
body = a.split("\r\n\r\n", 1)[1]
print("ANSWER:", " | ".join(l for l in body.split("\r\n") if l.startswith(("m=", "a=rtpmap", "a=fmtp"))))
dialog("ACK", a, cseq)
if PKT and PKT.startswith("recv:"):
    out = open(PKT[5:], "wb"); r.settimeout(0.2); end = time.time() + 4; cnt = 0
    while time.time() < end:
        recv(0.01)  # answer in-dialog requests (re-INVITE) while recording
        try: d = r.recv(2048)
        except socket.timeout: continue
        if len(d) > 12 and 96 <= (d[1] & 0x7f) < 100:
            pl = d[12 + 4 * (d[0] & 0x0f):]; out.write(struct.pack(">HI", len(pl), cnt)); out.write(pl); cnt += 1
    out.close(); print("RTP received: %d packets" % cnt)
elif PKT:
    rport = int(re.search(r"^m=audio (\d+)", body, re.M).group(1))
    rhost = re.search(r"^c=IN IP4 (\S+)", body, re.M).group(1)
    pts = re.search(r"^m=audio \d+ RTP/AVP ([\d ]+)", body, re.M).group(1).split()
    pt = int(next(x for x in pts if re.search(r"a=rtpmap:%s (%s)/" % (x, {"g722": "G722", "pcma": "PCMA", "opus": "opus", "opusdtx": "opus"}.get(VAR, "AMR-WB|EVS")), body)))
    step = 160 if VAR in ("g722", "pcma") else 960 if VAR.startswith("opus") else 320  # RTP clock per 20 ms frame (G.722 uses 8 kHz, Opus 48 kHz)
    data = open(PKT, "rb").read(); off = 0; seq = random.randint(0, 60000); ts = random.randint(0, 1 << 30)
    ssrc = random.getrandbits(32); idx = sent = 0; t0 = time.time()
    rxf = open(os.environ["AMR_TEST_RX"], "wb") if os.environ.get("AMR_TEST_RX") else None; rxn = 0; r.setblocking(False)
    RR_LOSS = float(os.environ["AMR_TEST_RR_LOSS"]) if os.environ.get("AMR_TEST_RR_LOSS") else None
    rr_ssrc = None; rr_seq = rr_n = 0
    while off < len(data):
        n, fidx = struct.unpack(">HI", data[off:off + 6]); pl = data[off + 6:off + 6 + n]; off += 6 + n
        lose = LOSSRNG.random() * 100 < LOSS if LOSS else False
        if not (DROP and 3 <= idx % DROP < 3 + BURST and idx < DROP_UNTIL) and not lose:
            r.sendto(struct.pack(">BBHII", 0x80, pt | (0x80 if idx == 0 else 0), seq & 0xffff, (ts + step * fidx) & 0xffffffff, ssrc) + pl, (rhost, rport))
            sent += 1
        seq += 1; idx += 1
        recv(0.001)  # answer in-dialog requests (re-INVITE) while sending
        while rxf or RR_LOSS is not None:
            try: d = r.recv(2048)
            except (BlockingIOError, socket.timeout): break
            if len(d) > 12 and 96 <= (d[1] & 0x7f) < 128:
                rr_ssrc, rr_seq = struct.unpack(">I", d[8:12])[0], struct.unpack(">H", d[2:4])[0]; rr_n += 1
                if rxf:  # AMR_TEST_RX_TS: the RTP timestamp instead of the packet index
                    tag = struct.unpack(">I", d[4:8])[0] if os.environ.get("AMR_TEST_RX_TS") else rxn
                    rxf.write(struct.pack(">HI", len(d) - 12 - 4 * (d[0] & 0x0f), tag)); rxf.write(d[12 + 4 * (d[0] & 0x0f):]); rxn += 1
        if RR_LOSS is not None and rr_ssrc is not None and idx % 100 == 0:
            # RTCP receiver report claiming RR_LOSS percent loss of Asterisk's stream (cumulative), to rport + 1
            lost = int(rr_n * RR_LOSS / 100); frac = min(255, int(256 * RR_LOSS / 100))  # of the packets sent to us
            r.sendto(struct.pack(">BBHI", 0x81, 201, 7, ssrc) + struct.pack(">IIIIII", rr_ssrc, (frac << 24) | (lost & 0xffffff),
                     rr_seq, 0, 0, 0), (rhost, rport + 1))
        # pace by the frame index too: with DTX it jumps (silent frames are not sent), like the timestamp
        time.sleep(max(0, t0 + (max(idx * PTIME, (fidx + 1) * 20) + random.uniform(0, JITTER)) / 1000 - time.time()))
    print("RTP: %d packets, %d sent, %d dropped, pt %d" % (idx, sent, idx - sent, pt))
    if rxf: rxf.close(); print("RTP received: %d packets" % rxn)
    time.sleep(0.5)
else:
    time.sleep(1)
dialog("BYE", a, cseq + 1)
b = recv(3)
while b and not re.search(r"^CSeq:\s*\d+\s+BYE", b, re.M | re.I): b = recv(3)
print("BYE:", b.split("\r\n")[0] if b else "no answer")
