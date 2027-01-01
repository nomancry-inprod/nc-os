"""Run with a free loopback port 11434, or --live with Ollama already running."""
import json
import sys
import tempfile
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from qemu_e2e import read_until, send_cmd, start_qemu, stop_qemu


class OllamaStub(BaseHTTPRequestHandler):
    def do_POST(self):
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path != "/api/generate" or data["stream"] is not False or data["model"] != "qwen2.5:0.5b":
            self.send_error(400)
            return
        if data["prompt"] == "stall":
            time.sleep(40)
            return
        if data["prompt"] != 'hello "NC"':
            self.send_error(404)
            return
        body = json.dumps({"response": "host says\n" + "x" * 3000 + " END"}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def check(live):
    with tempfile.NamedTemporaryFile() as disk:
        disk.truncate(1024 * 1024)
        proc = start_qemu("build/ncos.iso", disk.name)
        try:
            read_until(proc, "nc-os:/> ", timeout=20)
            if live:
                out = send_cmd(proc, "ai llm Reply with just the word PONG.", timeout=45)
                print(out)
                assert "[ai-llm] " in out and "PONG" in out.split("[ai-llm] ")[-1], out
                return
            out = send_cmd(proc, 'ai llm hello "NC"', timeout=40)
            assert "host says" in out and "x" * 3000 + " END" in out, out
            print("Multi-segment response OK", flush=True)
            assert "HTTP error" in send_cmd(proc, "ai llm missing", timeout=40)
            assert "[ai-llm] timeout" in send_cmd(proc, "ai llm stall", timeout=45)
            assert "host says" in send_cmd(proc, 'ai llm hello "NC"', timeout=40)
            print("HTTP error, timeout and retry OK")
        finally:
            stop_qemu(proc)


if __name__ == "__main__":
    if "--live" in sys.argv:
        # Cold model loading can exceed the guest TCP deadline.
        request = urllib.request.Request(
            "http://127.0.0.1:11434/api/generate",
            data=json.dumps({"model": "qwen2.5:0.5b", "prompt": "", "stream": False}).encode(),
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(request, timeout=120) as response:
            assert json.load(response)["done"]
        check(True)
    else:
        with ThreadingHTTPServer(("127.0.0.1", 11434), OllamaStub) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                check(False)
            finally:
                server.shutdown()
