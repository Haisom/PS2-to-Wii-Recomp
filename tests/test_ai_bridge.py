"""Synthetic prompt exchange. No installed agent, account, network or game required."""
import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from tools import ai_bridge as bridge


def request(args, **data):
    return bridge.one_request(bridge.arguments(["--json", *args]), io.BytesIO(json.dumps(data).encode()))


class BridgeTests(unittest.TestCase):
    def test_prepare_only(self):
        with patch.object(bridge, "ask_local") as local:
            result = request([], action="prepare", prompt="Which test covers the compiler?")
            self.assertIn("Which test", result["text"])
            self.assertEqual(result["via"], "prepare")
            local.assert_not_called()

    def test_no_implicit_cloud_or_file_access(self):
        with patch.object(bridge, "local_http") as http, patch.object(bridge, "hm_agent") as hm:
            for action in ("local", "client", "run", "read"):
                with self.assertRaises(bridge.BridgeError):
                    request([], action=action, prompt="example")
            for key in ("workspace", "endpoint", "files", "model", "allow_client", "command"):
                with self.assertRaises(bridge.BridgeError):
                    request([], action="prepare", prompt="example", **{key: "untrusted"})
            http.assert_not_called()
            hm.assert_not_called()

    def test_reject_bad_inputs(self):
        args = bridge.arguments(["--json"])
        for data in (b"{}", b"[]", b'{"prompt":', b"\xff", b"x" * 32769):
            with self.assertRaises(bridge.BridgeError):
                bridge.one_request(args, io.BytesIO(data))
        for prompt in ("", " ", "x" * 4001, "\x00", "\ud800", 1, None, ["x"]):
            with self.assertRaises(bridge.BridgeError):
                request([], action="prepare", prompt=prompt)

    def test_endpoint_is_loopback_and_does_not_follow_redirect(self):
        options = ["--local-port", "8080", "--model", "local"]
        with patch.object(bridge.http.client, "HTTPConnection") as connect:
            conn = connect.return_value
            response = conn.getresponse.return_value
            response.status = 200
            response.read.return_value = b'{"choices":[{"message":{"content":"test result"}}]}'
            reply = request(options, action="local", prompt="review")
            self.assertEqual(reply, {"via": "local", "text": "test result"})
            connect.assert_called_once_with("127.0.0.1", 8080, timeout=120)
            method, path, body, headers = conn.request.call_args.args
            self.assertEqual((method, path), ("POST", "/v1/chat/completions"))
            self.assertEqual(headers, {"Content-Type": "application/json"})
            self.assertEqual(json.loads(body)["messages"][-1]["content"], "review")
            response.status = 302
            with self.assertRaises(bridge.BridgeError):
                request(options, action="local", prompt="review")
            self.assertEqual(conn.request.call_count, 2)
            self.assertEqual(conn.close.call_count, 2)

    def test_malformed_response_stays_local(self):
        options = ["--local-port", "8080", "--model", "local"]
        with patch.object(bridge.http.client, "HTTPConnection") as connect:
            response = connect.return_value.getresponse.return_value
            response.status = 200
            for raw in (b"{}", b"not json", b"x" * 65537, b'{"choices":[]}'):
                response.read.return_value = raw
                with self.assertRaises(bridge.BridgeError):
                    request(options, action="local", prompt="review")

    def test_local_worker_uses_fixed_paths_and_literal_task(self):
        with tempfile.TemporaryDirectory() as temp:
            script = Path(temp) / "hm_connector.py"
            script.write_text("import json,sys\nprint(json.dumps({'ok': True, 'result': sys.argv[-1]}))\n")
            config = ["--hm-agent", str(script), "--workspace", temp]
            task = "--root example & other"
            self.assertEqual(request(config, action="local", prompt=task)["text"], task)
            with self.assertRaises(bridge.BridgeError):
                request(config, action="local", prompt="x" * 501)
            script.write_text("raise SystemExit('private diagnostics')\n")
            with self.assertRaises(bridge.BridgeError) as caught:
                request(config, action="local", prompt="brief")
            self.assertNotIn("private diagnostics", str(caught.exception))

    def test_invalid_configurations(self):
        for flags in (["--allow-client"], ["--workspace", "."], ["--model", "m"],
                      ["--local-port", "8080"], ["--local-port", "0", "--model", "m"],
                      ["--local-port", "8080", "--model", "m", "--hm-agent", "hm_connector.py"]):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                bridge.arguments(["--json", *flags])

    def test_renamed_agent_and_legacy_entry_points(self):
        with tempfile.TemporaryDirectory() as temp:
            for name in ("haisom_connector.py", "hm_connector.py"):
                worker = Path(temp) / name
                worker.touch()
                for flag in ("--haisom-agent", "--hm-agent"):
                    args = bridge.arguments(["--stdio", flag, str(worker), "--workspace", temp])
                    self.assertEqual(args.hm_agent, worker.resolve())
            other = Path(temp) / "main.py"
            other.touch()
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                bridge.arguments(["--stdio", "--haisom-agent", str(other), "--workspace", temp])
