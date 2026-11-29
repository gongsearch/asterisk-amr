#!/usr/bin/env python3
"""Minimal UAS for the AMR pass-through test (2026-11-29): answers one INVITE with AMR-WB in the
given configuration, records the received RTP payloads for some seconds, answers BYE.
usage: uas.py <port> <variant: be|oa|crc|robust|il|all> <outfile> <seconds>"""
import os, re, socket, struct, sys, time

PORT, VAR, OUT, SECS = int(sys.argv[1]), sys.argv[2], sys.argv[3], float(sys.argv[4])
HOST = os.environ.get("AMR_TEST_HOST", "127.0.0.1")
FMTP = {"be": "", "oa": "octet-align=1", "crc": "octet-align=1;crc=1", "robust": "octet-align=1;robust-sorting=1",
        "il": "octet-align=1;interleaving=12", "all": "octet-align=1;crc=1;robust-sorting=1;interleaving=12"}[VAR]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((HOST, PORT)); s.settimeout(0.2)
r = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); r.bind((HOST, 0)); r.settimeout(0.05); RTP = r.getsockname()[1]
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
        if meth == "INVITE":
            body = m.split("\r\n\r\n", 1)[1]
            pt = int(re.search(r"a=rtpmap:(\d+) AMR-WB/16000", body).group(1))
            sdp = ("v=0\r\no=- 2 2 IN IP4 {h}\r\ns=-\r\nc=IN IP4 {h}\r\nt=0 0\r\nm=audio {p} RTP/AVP {pt}\r\n"
                   "a=rtpmap:{pt} AMR-WB/16000\r\n{f}a=ptime:20\r\na=sendrecv\r\n").format(
                h=HOST, p=RTP, pt=pt, f=("a=fmtp:%d %s\r\n" % (pt, FMTP)) if FMTP else "")
            resp = ("SIP/2.0 200 OK\r\n%s\r\nTo: %s;tag=uas1\r\nContact: <sip:uas@%s:%d>\r\nContent-Type: application/sdp\r\n"
                    "Content-Length: %d\r\n\r\n%s" % (hdrs(m), to, HOST, PORT, len(sdp), sdp))
            s.sendto(resp.encode(), addr); answered = answered or time.time()
        elif meth in ("BYE", "OPTIONS", "UPDATE", "ACK"):
            if meth != "ACK":
                s.sendto(("SIP/2.0 200 OK\r\n%s\r\nTo: %s\r\nContent-Length: 0\r\n\r\n" % (hdrs(m), to)).encode(), addr)
            if meth == "BYE":
                break
    except socket.timeout:
        pass
    while True:
        try:
            d = r.recv(2048)
        except socket.timeout:
            break
        if recording and len(d) > 12 and (d[1] & 0x7f) == pt:
            pl = d[12 + 4 * (d[0] & 0x0f):]; out.write(struct.pack(">HI", len(pl), cnt)); out.write(pl); cnt += 1
    if answered and time.time() - answered > SECS:
        recording = False  # keep answering SIP until the BYE arrives
out.close()
print("UAS %s: answered=%s, %d RTP packets" % (VAR, bool(answered), cnt))
