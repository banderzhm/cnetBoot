"""A local peer deliberately leaves the HTTP/2 handshake pending."""
import socketserver
import subprocess
import sys
import threading


class SilentPeer(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(4)
        while self.request.recv(4096):
            pass


if __name__ == "__main__":
    with socketserver.ThreadingTCPServer(("127.0.0.1", 0), SilentPeer) as server:
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            subprocess.run([sys.argv[1], "--stall", "http://127.0.0.1:%d" % server.server_address[1]],
                           timeout=7, check=True)
        finally:
            server.shutdown()
            worker.join()
