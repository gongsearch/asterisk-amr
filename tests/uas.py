#!/usr/bin/env python3
"""Minimal UAS for the AMR pass-through test (2026-11-29): answers one INVITE with AMR-WB in the
given configuration, records the received RTP payloads for some seconds, answers BYE.
usage: uas.py <port> <variant: be|oa|crc|robust|il|all> <outfile> <seconds>"""
import os, re, socket, struct, sys, time

PORT, VAR, OUT, SECS = int(sys.argv[1]), sys.argv[2], sys.argv[3], float(sys.argv[4])
HOST = os.environ.get("AMR_TEST_HOST", "127.0.0.1")
FMTP = {"be": "", "oa": "octet-align=1", "crc": "octet-align=1;crc=1", "robust": "octet-align=1;robust-sorting=1",
        "il": "octet-align=1;interleaving=12", "all": "octet-align=1;crc=1;robust-sorting=1;interleaving=12",
        "evs": "", "evshf": "hf-only=1", "g722": "", "pcma": "", "evs2": "ch-recv=2"}[VAR]
CODEC = "EVS/16000" if VAR.startswith("evs") else "G722/8000" if VAR == "g722" else "PCMA/8000" if VAR == "pcma" else "AMR-WB/16000"
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((HOST, PORT)); s.settimeout(0.01)
r = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); r.bind((HOST, 0)); r.setblocking(False); RTP = r.getsockname()[1]
out = open(OUT, "wb"); cnt = 0; end = time.time() + 30; answered = None; pt = None; callid = None; recording = True

def hdrs(m):
    return "\r\n".join(l for l in m.split("\r\n") if re.match(r"(Via|From|Call-ID|CSeq):", l, re.I))

while time.time() < end:
    try:
        d, addr = s.recvfrom(65535); m = d.decode(errors="replace")
        meth = m.split(" ", 1)[0]
        cid = re.search(r"^(?:Call-ID|i):\s*(\S+)", m, re.M | re.I).group(1)
        if meth == "INVITE" and callid is None:
            callid = cid
        if cid != callid:  # stale retransmission of an earlier test call: answer it, otherwise ignore
            if meth not in ("ACK",) and not m.startswith("SIP/2.0"):
                to0 = re.search(r"^(?:To|t):\s*(.*)$", m, re.M | re.I).group(1).strip()
                s.sendto(("SIP/2.0 200 OK\r\n%s\r\nTo: %s\r\nContent-Length: 0\r\n\r\n" % (hdrs(m), to0)).encode(), addr)
            continue
        to = re.search(r"^(?:To|t):\s*(.*)$", m, re.M | re.I).group(1).strip()
        if meth == "INVITE" and answered and ";tag=uas1" in to:
            body = m.split("\r\n\r\n", 1)[1]
            mm = re.search(r"a=rtpmap:(\d+) " + CODEC, body)
            if not mm:
                s.sendto(("SIP/2.0 488 Not Acceptable Here\r\n%s\r\nTo: %s\r\nContent-Length: 0\r\n\r\n" % (hdrs(m), to)).encode(), addr)
                print("re-INVITE without %s -> 488" % CODEC)
                continue
            print("re-INVITE with %s -> 200" % CODEC)
        if meth == "INVITE":
            body = m.split("\r\n\r\n", 1)[1]
            mm = re.search(r"a=rtpmap:(\d+) " + CODEC, body)
            pt = int(mm.group(1)) if mm else 9
            sdp = ("v=0\r\no=- 2 2 IN IP4 {h}\r\ns=-\r\nc=IN IP4 {h}\r\nt=0 0\r\nm=audio {p} RTP/AVP {pt}\r\n"
                   "a=rtpmap:{pt} {c}\r\n{f}a=ptime:20\r\na=sendrecv\r\n").format(c=CODEC, 
                h=HOST, p=RTP, pt=pt, f=("a=fmtp:%d %s\r\n" % (pt, FMTP)) if FMTP else "")
            resp = ("SIP/2.0 200 OK\r\n%s\r\nTo: %s\r\nContact: <sip:uas@%s:%d>\r\nContent-Type: application/sdp\r\n"
                    "Content-Length: %d\r\n\r\n%s" % (hdrs(m), to, HOST, PORT, len(sdp), sdp))
            s.sendto(resp.encode().replace(b"\r\nTo: %s\r\n" % to.encode(), b"\r\nTo: %s\r\n" % (to if ";tag=" in to else to + ";tag=uas1").encode()), addr)
            answered = answered or time.time()
        elif meth in ("BYE", "OPTIONS", "UPDATE", "ACK"):
            if meth != "ACK":
                s.sendto(("SIP/2.0 200 OK\r\n%s\r\nTo: %s\r\nContent-Length: 0\r\n\r\n" % (hdrs(m), to)).encode(), addr)
            if meth == "BYE":
                break
    except socket.timeout:
        pass
    while True:  # drain what is there (a blocking drain never ended during a stream: SIP was not answered)
        try:
            d = r.recv(2048)
        except (BlockingIOError, socket.timeout):
            break
        if recording and len(d) > 12 and (d[1] & 0x7f) == pt:
            pl = d[12 + 4 * (d[0] & 0x0f):]; out.write(struct.pack(">HI", len(pl), cnt)); out.write(pl); cnt += 1
    if answered and time.time() - answered > SECS:
        recording = False  # keep answering SIP until the BYE arrives
out.close()
print("UAS %s: answered=%s, %d RTP packets" % (VAR, bool(answered), cnt))
