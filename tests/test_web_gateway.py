#!/usr/bin/env python3
"""web/serve.py: the page's files and the UDP gateway (docs/web.md "The gateway")."""
import base64
import hashlib
import http.client
import http.server
import importlib.util
import os
import pathlib
import re
import socket
import struct
import tempfile
import threading
import time
import unittest
import urllib.parse

SERVE = pathlib.Path(__file__).resolve().parent.parent / 'web' / 'serve.py'
spec = importlib.util.spec_from_file_location('hailstone_web_serve', SERVE)
serve = importlib.util.module_from_spec(spec)
spec.loader.exec_module(serve)


def frame(opcode, payload, *, fin=True, masked=True, reserved=0):
    head = bytes([(0x80 if fin else 0) | reserved | opcode])
    bit = 0x80 if masked else 0
    if len(payload) < 126:
        head += bytes([bit | len(payload)])
    elif len(payload) < 65536:
        head += bytes([bit | 126]) + struct.pack('!H', len(payload))
    else:
        head += bytes([bit | 127]) + struct.pack('!Q', len(payload))
    if not masked:
        return head + payload
    key = os.urandom(4)
    return head + key + bytes(b ^ key[i % 4] for i, b in enumerate(payload))


def datagram(address, port, payload):
    family = 6 if ':' in address else 4
    packed = socket.inet_pton(socket.AF_INET6 if family == 6 else socket.AF_INET, address)
    return bytes([1, family]) + packed + struct.pack('!H', port) + payload


class Page:
    """A browser's end of one WebSocket."""

    def __init__(self, port, headers=None, path='/udp'):
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=5)
        self.key = base64.b64encode(os.urandom(16)).decode()
        sent = {'Host': f'127.0.0.1:{port}', 'Origin': f'http://127.0.0.1:{port}', 'Upgrade': 'websocket',
                'Connection': 'keep-alive, Upgrade', 'Sec-WebSocket-Key': self.key, 'Sec-WebSocket-Version': '13'}
        sent.update(headers or {})
        lines = [f'GET {path} HTTP/1.1'] + [f'{k}: {v}' for k, v in sent.items() if v is not None]
        self.sock.sendall(('\r\n'.join(lines) + '\r\n\r\n').encode())
        self.data = b''
        while b'\r\n\r\n' not in self.data:
            got = self.sock.recv(4096)
            if not got:
                break
            self.data += got
        head, _, self.data = self.data.partition(b'\r\n\r\n')
        self.status_line, *rest = head.decode().split('\r\n')
        self.status = int(self.status_line.split()[1])
        self.headers = {k.lower(): v for k, v in (line.split(': ', 1) for line in rest)}

    def send(self, payload, opcode=2, **how):
        self.sock.sendall(frame(opcode, payload, **how))

    def _need(self, count):
        while len(self.data) < count:
            got = self.sock.recv(65536)
            if not got:
                raise EOFError
            self.data += got
        out, self.data = self.data[:count], self.data[count:]
        return out

    def receive(self, timeout=5):
        self.sock.settimeout(timeout)
        first, second = self._need(2)
        assert not second & 0x80, 'a server does not mask'
        length = second & 127
        if length == 126:
            length = struct.unpack('!H', self._need(2))[0]
        elif length == 127:
            length = struct.unpack('!Q', self._need(8))[0]
        return first & 15, self._need(length)

    def close(self):
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


class ServeTest(unittest.TestCase):
    def serve(self, upstream=None, **settings):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        pathlib.Path(folder.name, 'index.html').write_text('the page')
        pathlib.Path(folder.name, 'a.mjs').write_text('1')
        values = {'allow': [], 'host_names': [], 'max_connections': 64, 'verbose': False} | settings
        server = serve.make_server(folder.name, '127.0.0.1', 0, **values)
        server.upstream = upstream or server.upstream
        self.server = server
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return server.server_address[1]


class GatewayTest(ServeTest):
    def udp(self, address='127.0.0.1'):
        s = socket.socket(socket.AF_INET6 if ':' in address else socket.AF_INET, socket.SOCK_DGRAM)
        s.bind((address, 0))
        s.settimeout(5)
        self.addCleanup(s.close)
        return s

    def closed_with(self, page):
        opcode, payload = page.receive()
        self.assertEqual(opcode, 8)
        return struct.unpack('!H', payload[:2])[0]

    def test_files_have_the_isolation_headers(self):
        port = self.serve()
        page = Page(port, {'Upgrade': None, 'Connection': 'close', 'Origin': None}, '/a.mjs')
        self.assertEqual(page.status, 200)
        self.assertEqual(page.headers['cross-origin-opener-policy'], 'same-origin')
        self.assertEqual(page.headers['cross-origin-embedder-policy'], 'require-corp')
        self.assertEqual(page.headers['content-type'], 'text/javascript')
        page.close()

    def test_handshake(self):
        port = self.serve()
        with Page(port) as page:
            self.assertEqual(page.status_line.split()[0], 'HTTP/1.1')
            self.assertEqual(page.status, 101)
            accept = hashlib.sha1((page.key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()
            self.assertEqual(page.headers['sec-websocket-accept'], base64.b64encode(accept).decode())
            self.assertNotIn('sec-websocket-extensions', page.headers)

    def test_other_sites_and_names_are_refused(self):
        port = self.serve()
        for headers, status in [({'Origin': 'http://evil.example'}, 403), ({'Origin': None}, 403),
                                ({'Origin': 'null'}, 403), ({'Origin': f'http://127.0.0.1:{port + 1}'}, 403),
                                ({'Host': f'evil.example:{port}', 'Origin': f'http://evil.example:{port}'}, 403),
                                ({'Sec-WebSocket-Version': '8'}, 426), ({'Upgrade': None}, 400)]:
            with self.subTest(headers), Page(port, headers) as page:
                self.assertEqual(page.status, status)
        with Page(port, {'Host': 'evil.example', 'Upgrade': None, 'Origin': None}, '/') as page:
            self.assertEqual(page.status, 403)
        with Page(port, {'Host': f'localhost:{port}', 'Origin': f'http://localhost:{port}'}) as page:
            self.assertEqual(page.status, 101)

    def test_a_named_host(self):
        port = self.serve(host_names=['play.example'])
        with Page(port, {'Host': 'play.example', 'Origin': 'https://play.example'}) as page:
            self.assertEqual(page.status, 101)

    def test_datagrams_both_ways(self):
        port = self.serve()
        for address in ['127.0.0.1', '::1'] if socket.has_ipv6 else ['127.0.0.1']:
            with self.subTest(address), Page(port) as page:
                game = self.udp(address)
                to = game.getsockname()[1]
                for payload in [b'', b'\x00\x01hello', os.urandom(512), os.urandom(30000)]:
                    page.send(datagram(address, to, payload))
                    got, sender = game.recvfrom(65535)
                    self.assertEqual(got, payload)
                    game.sendto(payload[::-1], sender)
                    self.assertEqual(page.receive(), (2, datagram(address, to, payload[::-1])))

    def test_only_who_was_sent_to_may_answer(self):
        port = self.serve()
        game, stranger = self.udp(), self.udp()
        with Page(port) as page:
            page.send(datagram('127.0.0.1', game.getsockname()[1], b'x'))
            _, gateway = game.recvfrom(100)
            stranger.sendto(b'stranger', gateway)
            game.sendto(b'game', gateway)
            self.assertTrue(page.receive()[1].endswith(b'game'))

    def test_a_dead_port_does_not_end_it(self):
        port = self.serve()
        dead = self.udp()
        dead_port = dead.getsockname()[1]
        dead.close()
        game = self.udp()
        with Page(port) as page:
            for _ in range(5):
                page.send(datagram('127.0.0.1', dead_port, b'x'))
            page.send(datagram('127.0.0.1', game.getsockname()[1], b'alive'))
            self.assertEqual(game.recvfrom(100)[0], b'alive')

    def test_a_burst_comes_whole_and_in_order(self):
        port = self.serve()
        game = self.udp()
        with Page(port) as page:
            page.send(datagram('127.0.0.1', game.getsockname()[1], b'x'))
            _, gateway = game.recvfrom(100)
            for n in range(1000):
                game.sendto(struct.pack('!I', n) * 100, gateway)
            for n in range(1000):
                self.assertEqual(page.receive()[1][8:12], struct.pack('!I', n))

    def test_split_frames_and_fragments(self):
        port = self.serve()
        game = self.udp()
        message = datagram('127.0.0.1', game.getsockname()[1], b'in pieces')
        with Page(port) as page:
            for byte in frame(2, message):
                page.sock.sendall(bytes([byte]))
            self.assertEqual(game.recvfrom(100)[0], b'in pieces')
            page.send(message[:4], fin=False)
            page.send(b'ping', opcode=9)
            page.send(message[4:], opcode=0)
            self.assertEqual(game.recvfrom(100)[0], b'in pieces')
            self.assertEqual(page.receive(), (10, b'ping'))

    def test_broken_frames_close(self):
        port = self.serve()
        many = b'\x82\xff' + struct.pack('!Q', 1 << 40) + b'mask'
        for name, raw, code in [('no mask', frame(2, b'x', masked=False), 1002), ('text', frame(1, b'x'), 1003),
                                ('reserved', frame(2, b'x', reserved=0x40), 1002), ('opcode', frame(3, b''), 1002),
                                ('huge', many, 1009), ('long ping', frame(9, b'x' * 126), 1002),
                                ('split ping', frame(9, b'', fin=False), 1002), ('lone rest', frame(0, b'x'), 1002),
                                ('new inside', frame(2, b'x', fin=False) + frame(2, b'x'), 1002),
                                ('fragments too long', frame(2, b'x' * 40000, fin=False) + frame(0, b'x' * 40000), 1009),
                                ('empty', frame(2, b''), 1002), ('type', frame(2, b'\x09'), 1002),
                                ('family', frame(2, b'\x01\x05abcdefgh'), 1002), ('short', frame(2, b'\x01\x04ab'), 1002),
                                ('long name', frame(2, b'\x02' + b'a' * 254), 1002)]:
            with self.subTest(name), Page(port) as page:
                page.sock.sendall(raw)
                self.assertEqual(self.closed_with(page), code)

    def test_close_is_answered(self):
        with Page(self.serve()) as page:
            page.send(struct.pack('!H', 1000), opcode=8)
            self.assertEqual(self.closed_with(page), 1000)
            self.assertEqual(page.sock.recv(10), b'')

    def test_lookup(self):
        port = self.serve()
        with Page(port) as page:
            page.send(b'\x02localhost')
            _, answer = page.receive()
            self.assertEqual(answer[0], 2)
            self.assertIn(b'\x04\x7f\x00\x00\x01', answer[1:])
        with Page(port) as page:
            page.send(b'\x02no-such-host.invalid')
            self.assertEqual(page.receive(30)[1][0], 3)
        for bad in [b'\x02', b'\x02\xff\xfe', b'\x02' + b'a' * 100 + b'.example']:
            with self.subTest(bad), Page(port) as page:
                page.send(bad)
                opcode, answer = page.receive(30)
                self.assertTrue(opcode == 8 or answer[0] == 3, answer)

    def refused(self, port, address, to):
        """Whether a datagram to there is dropped: one to an allowed place after it is not."""
        with Page(port) as page:
            page.send(datagram(address, to.getsockname()[1], b'x'))
            to.settimeout(0.4)
            try:
                to.recvfrom(100)
                return False
            except TimeoutError:
                return True

    def test_destinations(self):
        game = self.udp()
        at = game.getsockname()[1]
        self.assertFalse(self.refused(self.serve(allow=['127.0.0.0/8']), '127.0.0.1', game))
        self.assertFalse(self.refused(self.serve(allow=[f'localhost:{at}']), '127.0.0.1', game))
        self.assertFalse(self.refused(self.serve(allow=[f'127.0.0.1:{at - 1}-{at}']), '127.0.0.1', game))
        self.assertTrue(self.refused(self.serve(allow=[f'127.0.0.1:{at - 1}']), '127.0.0.1', game))
        self.assertTrue(self.refused(self.serve(allow=['192.0.2.0/24']), '127.0.0.1', game))
        self.assertTrue(self.refused(self.serve(allow=['[::1]:5998']), '127.0.0.1', game))
        self.assertTrue(self.refused(self.serve(), '0.0.0.0', game)) # Linux sends it to this computer
        self.assertTrue(self.refused(self.serve(allow=['192.0.2.0/24']), '::ffff:127.0.0.1', game))

    def test_a_filtered_lookup(self):
        with Page(self.serve(allow=['192.0.2.0/24'])) as page:
            page.send(b'\x02localhost')
            self.assertEqual(page.receive()[1][0], 3)

    def named(self, port, name='0123456789abcdef' * 2):
        page = Page(port, {'Sec-WebSocket-Protocol': f'hailstone-{name}'})
        self.addCleanup(page.close)
        return page

    def sender(self, page, game, text=b'x'):
        """Who the game server sees."""
        page.send(datagram('127.0.0.1', game.getsockname()[1], text))
        data, sender = game.recvfrom(100)
        self.assertEqual(data, text)
        return sender

    def test_a_lost_connection_is_taken_up_again(self):
        port, game = self.serve(), self.udp()
        first = self.named(port)
        self.assertEqual(first.headers['sec-websocket-protocol'], 'hailstone-' + '0123456789abcdef' * 2)
        before = self.sender(first, game)
        first.close()
        time.sleep(0.2)
        game.sendto(b'meanwhile', before)
        second = self.named(port)
        self.assertEqual(second.receive()[1][8:], b'meanwhile')
        self.assertEqual(self.sender(second, game), before)

    def test_a_page_back_before_its_old_connection_is_missed(self):
        port, game = self.serve(), self.udp()
        first = self.named(port)
        before = self.sender(first, game)
        second = self.named(port)
        self.assertEqual(self.sender(second, game), before)
        with self.assertRaises((EOFError, ConnectionError)):
            while True:
                first.receive()
        game.sendto(b'still', before)  # the old one's end did not close the sockets
        self.assertEqual(second.receive()[1][8:], b'still')

    def test_only_the_same_name_takes_it_up(self):
        port, game = self.serve(), self.udp()
        first = self.named(port)
        before = self.sender(first, game)
        first.close()
        self.assertNotEqual(self.sender(self.named(port, 'f' * 32), game), before)
        with Page(port) as unnamed:
            self.assertNotEqual(self.sender(unnamed, game), before)

    def test_a_closed_one_is_not_kept(self):
        port, game = self.serve(), self.udp()
        first = self.named(port)
        before = self.sender(first, game)
        first.send(struct.pack('!H', 1001), opcode=8)
        self.assertEqual(first.receive()[0], 8)
        time.sleep(0.2)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as free:
            free.bind(('', before[1]))  # its port is free again

    def test_a_kept_one_expires(self):
        kept, serve.KEEP_SECONDS = serve.KEEP_SECONDS, 0.2
        self.addCleanup(setattr, serve, 'KEEP_SECONDS', kept)
        port, game = self.serve(), self.udp()
        first = self.named(port)
        before = self.sender(first, game)
        first.close()
        time.sleep(0.8)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as free:
            free.bind(('', before[1]))

    def test_an_open_relay_is_not_started(self):
        with self.assertRaises((SystemExit, ValueError)):
            serve.make_server('.', '0.0.0.0', 0, allow=[], host_names=[], max_connections=1, verbose=False)

    def test_too_many(self):
        port = self.serve(max_connections=1)
        with Page(port) as first:
            self.assertEqual(first.status, 101)
            with Page(port) as second:
                self.assertEqual(second.status, 503)
        for _ in range(50): # its place is free again once it is gone
            with Page(port) as third:
                if third.status == 101:
                    return
            time.sleep(0.05)
        self.fail('the closed connection still counts')


class GitHub:
    """A stand-in for GitHub: answers by path."""

    def __init__(self, test, answers):
        class Answer(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                self.server.asked.append((self.path, dict(self.headers)))
                self.wfile.write(answers[self.path].replace(b'PORT', str(self.server.server_port).encode()))
                self.close_connection = True

            def log_message(self, *_):
                pass

        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Answer)
        self.server.asked = []
        self.port, self.asked = self.server.server_port, self.server.asked
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        test.addCleanup(self.server.server_close)
        test.addCleanup(self.server.shutdown)


class LocalUpstream(serve.Upstream):
    """The gateway's own, with one port of this computer in GitHub's place."""

    def __init__(self, port):
        super().__init__()
        self.base = f'http://127.0.0.1:{port}/'

    def allows(self, url):
        return url.startswith(self.base)


def answer(body, *headers, status='200 OK'):
    return '\r\n'.join([f'HTTP/1.1 {status}', *headers, '', '']).encode() + body


class FetchTest(ServeTest):
    def fetch(self, port, url, headers=None):
        """The status, the headers and the body, as a browser reads them (a cut one raises)."""
        connection = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
        self.addCleanup(connection.close)
        connection.request('GET', '/fetch?url=' + urllib.parse.quote(url, safe=''),
                           headers={'X-Hailstone-Fetch': '1'} if headers is None else headers)
        got = connection.getresponse()
        return got.status, got.headers, got.read()

    def github(self, answers):
        github = GitHub(self, answers)
        port = self.serve(upstream=LocalUpstream(github.port))
        return port, github, f'http://127.0.0.1:{github.port}'

    def test_a_file_comes_through_its_redirects(self):
        port, github, base = self.github({
            '/latest': answer(b'', 'Location: /file?x=1&y=2', 'Content-Length: 0', status='302 Found'),
            '/file?x=1&y=2': answer(b'the add-on', 'Content-Length: 10', 'Content-Type: text/html')})
        status, headers, body = self.fetch(port, base + '/latest')
        self.assertEqual((status, body, headers['Content-Length']), (200, b'the add-on', '10'))
        self.assertEqual((headers['X-Hailstone-Status'], headers['X-Hailstone-Url']), ('200', base + '/file?x=1&y=2'))
        # Never a page of this site, whatever its sender calls it.
        self.assertEqual((headers['Content-Type'], headers['X-Content-Type-Options']),
                         ('application/octet-stream', 'nosniff'))
        self.assertEqual(github.asked[0][1]['User-Agent'], 'Hailstone')
        self.assertNotIn('X-Hailstone-Fetch', github.asked[0][1])

    def test_a_length_not_known_and_a_cut_file(self):
        port, _, base = self.github({
            '/chunks': answer(b'3\r\nadd\r\n3\r\n-on\r\n0\r\n\r\n', 'Transfer-Encoding: chunked'),
            '/cut-chunks': answer(b'3\r\nadd\r\n', 'Transfer-Encoding: chunked'),
            '/cut': answer(b'add', 'Content-Length: 6')})
        self.assertEqual(self.fetch(port, base + '/chunks')[2], b'add-on')
        for path in ('/cut-chunks', '/cut'):
            with self.assertRaises(http.client.IncompleteRead):
                self.fetch(port, base + path)

    def test_no_such_file(self):
        port, _, base = self.github({'/none': answer(b'<h1>', 'Content-Length: 4', status='404 Not Found')})
        status, headers, body = self.fetch(port, base + '/none')
        self.assertEqual((status, headers['X-Hailstone-Status'], body), (502, '404', b''))

    def test_a_redirect_elsewhere_is_not_followed(self):
        other = GitHub(self, {'/': answer(b'x', 'Content-Length: 1')})
        port, _, base = self.github({
            '/away': answer(b'', f'Location: http://127.0.0.1:{other.port}/', 'Content-Length: 0', status='302 Found'),
            '/file': answer(b'', 'Location: file:///etc/passwd', 'Content-Length: 0', status='302 Found')})
        status, headers, body = self.fetch(port, base + '/away')
        self.assertEqual((status, headers['X-Hailstone-Status']), (502, '0'))
        self.assertIn(b'may not come from', body)
        status, headers, body = self.fetch(port, base + '/file')
        self.assertEqual((status, headers['X-Hailstone-Status'], body), (502, '302', b''))  # Python's own rule
        self.assertEqual(other.asked, [])

    def test_only_the_page_may_ask(self):
        port, github, base = self.github({'/file': answer(b'x', 'Content-Length: 1')})
        self.assertEqual(self.fetch(port, base + '/file', {})[0], 403)
        self.assertEqual(self.fetch(port, base + '/file', {'X-Hailstone-Fetch': '1', 'Host': 'other.example'})[0], 403)
        # Another site's page has to ask first whether it may send the header.
        connection = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
        self.addCleanup(connection.close)
        connection.request('OPTIONS', '/fetch?url=x', headers={'Origin': 'https://other.example'})
        got = connection.getresponse()
        self.assertGreaterEqual(got.status, 400)
        self.assertIsNone(got.headers['Access-Control-Allow-Origin'])
        self.assertEqual(github.asked, [])

    def test_too_many_at_once(self):
        port, _, base = self.github({'/file': answer(b'x', 'Content-Length: 1')})
        self.server.fetches = threading.BoundedSemaphore(1)
        with self.server.fetches:
            self.assertIn(b'too many', self.fetch(port, base + '/file')[2])
        self.assertEqual(self.fetch(port, base + '/file')[2], b'x')

    def test_github_alone(self):
        upstream = serve.Upstream()
        for url in ('https://github.com/a/b/releases/latest/download/hailstone-addon.txt',
                    'https://release-assets.githubusercontent.com/x?sig=a%2Bb&y=1'):
            self.assertTrue(upstream.allows(url), url)
        for url in ('http://github.com/a', 'https://github.com', 'https://github.com:444/a', 'https://github.com.evil.example/',
                    'https://evil.example/github.com/', 'https://github.com@evil.example/', 'https://evil.example\\@github.com/',
                    'https://api.github.com/', 'https://127.0.0.1/', 'file:///etc/passwd', '', 'https://github.com/a\nb',
                    'https://github.com/a b', 'https://github.com/a\n', ' https://github.com/a'):
            self.assertFalse(upstream.allows(url), url)
            with self.assertRaises(OSError):
                upstream.open(url)

    def test_the_client_and_the_gateway_know_the_same_hosts(self):
        source = (SERVE.parent.parent / 'src/core/addon_source.cpp').read_text(encoding='utf-8')
        hosts = re.search(r'kHosts = \{(.*?)\};', source, re.DOTALL)[1]
        self.assertEqual(sorted(re.findall(r'"([^"]+)"', hosts)), sorted(serve.FETCH_HOSTS))


if __name__ == '__main__':
    unittest.main()
