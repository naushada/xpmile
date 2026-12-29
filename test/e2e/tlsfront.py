"""TLS terminator standing in for the cloud router: :9443 (TLS) -> :8099."""
import socket, ssl, sys, threading
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(sys.argv[1], sys.argv[2])
def pump(a, b):
    try:
        while True:
            d = a.recv(65536)
            if not d: break
            b.sendall(d)
    except OSError: pass
    for s in (a, b):
        try: s.shutdown(socket.SHUT_RDWR)
        except OSError: pass
l = socket.socket(); l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
l.bind(("127.0.0.1", 9443)); l.listen()
while True:
    c, _ = l.accept()
    try: c = ctx.wrap_socket(c, server_side=True)
    except Exception as e: print("tls", e, flush=True); continue
    u = socket.create_connection(("127.0.0.1", 8099))
    for a, b in ((c, u), (u, c)): threading.Thread(target=pump, args=(a, b), daemon=True).start()
