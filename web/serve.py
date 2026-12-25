#!/usr/bin/env python3
"""Serve the browser build, relay its UDP and fetch its add-ons (docs/web.md "The gateway", "Downloads").

A browser has no UDP, so the page opens a WebSocket to /udp for each UDP socket the game wants, and this program opens
the real one. Its messages are in docs/web.md.
"""
import argparse
import base64
import functools
import hashlib
import http.client
import http.server
import ipaddress
import re
import select
import socket
import struct
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

MAX_MESSAGE = 70000  # a UDP datagram and its address
PING_SECONDS = 20
SILENT_SECONDS = 60
WRITE_SECONDS = 10
DATAGRAMS_PER_PASS = 256
KEEP_SECONDS = 60  # a lost connection's UDP sockets, for the page to come back to

# Where add-ons come from: the hosts of addon_download_allowed (src/core/addon_source.cpp), and nothing else.
FETCH_HOSTS = ('github.com', 'raw.githubusercontent.com', 'codeload.github.com', 'objects.githubusercontent.com',
               'release-assets.githubusercontent.com')
FETCHES = 8  # at once
FETCH_BYTES = 1 << 30
FETCH_SECONDS = 30  # without a byte

CONTINUATION, TEXT, BINARY, CLOSE, PING, PONG = 0, 1, 2, 8, 9, 10
DATAGRAM, ADDRESSES, LOOKUP, ERROR = 1, 2, 2, 3


class ProtocolError(Exception):
    def __init__(self, code, text):
        super().__init__(text)
        self.code = code


class FrameReader:
    """RFC 6455 frames from a client, as whole messages."""

    def __init__(self):
        self.data = bytearray()
        self.opcode = None  # of the message whose fragments are coming
        self.message = bytearray()

    def feed(self, data):
        self.data += data
        while (frame := self._frame()) is not None:
            fin, opcode, payload = frame
            if opcode >= CLOSE:
                yield opcode, payload
                continue
            if (opcode == CONTINUATION) != (self.opcode is not None):
                raise ProtocolError(1002, 'fragments out of order')
            if opcode != CONTINUATION:
                self.opcode = opcode
            self.message += payload
            if fin:
                whole = self.opcode, bytes(self.message)
                self.opcode, self.message = None, bytearray()
                yield whole

    def _frame(self):
        if len(self.data) < 2:
            return None
        first, second = self.data[0], self.data[1]
        fin, opcode, length, at = bool(first & 0x80), first & 15, second & 127, 2
        if first & 0x70 or opcode not in (CONTINUATION, TEXT, BINARY, CLOSE, PING, PONG):
            raise ProtocolError(1002, 'unknown frame')
        if not second & 0x80:
            raise ProtocolError(1002, 'unmasked frame')
        if opcode >= CLOSE and (length > 125 or not fin):
            raise ProtocolError(1002, 'bad control frame')
        if length >= 126:
            form, size = ('!H', 2) if length == 126 else ('!Q', 8)
            if len(self.data) < at + size:
                return None
            length = struct.unpack_from(form, self.data, at)[0]
            at += size
        # Before the payload is waited for, so a length alone cannot make this buffer grow.
        if opcode < CLOSE and len(self.message) + length > MAX_MESSAGE:
            raise ProtocolError(1009, 'message too long')
        end = at + 4 + length
        if len(self.data) < end:
            return None
        key = bytes(self.data[at:at + 4])
        mask = int.from_bytes((key * (length // 4 + 1))[:length], 'big')
        payload = (int.from_bytes(self.data[at + 4:end], 'big') ^ mask).to_bytes(length, 'big')
        del self.data[:end]
        return fin, opcode, payload


def frame(opcode, payload):
    if len(payload) < 126:
        size = bytes([len(payload)])
    elif len(payload) < 65536:
        size = struct.pack('!BH', 126, len(payload))
    else:
        size = struct.pack('!BQ', 127, len(payload))
    return bytes([0x80 | opcode]) + size + payload


def packed(address):
    return bytes([address.version]) + address.packed


def plain(address):
    """An IPv4 address written as IPv6 is the IPv4 address: the rules must not be passed around by its spelling."""
    return getattr(address, 'ipv4_mapped', None) or address


class Destinations:
    """Where datagrams may go: --allow's networks and ports, or everywhere with none."""

    def __init__(self, allow):
        self.rules = [rule for text in allow for rule in self._parse(text)]

    @staticmethod
    def _parse(text):
        bracketed = re.fullmatch(r'\[([^\]]+)\](?::(\d+)(?:-(\d+))?)?', text)
        match = bracketed or re.fullmatch(r'([^:]+)(?::(\d+)(?:-(\d+))?)?', text)
        host, low, high = match.groups() if match else (text, None, None)  # else a bare IPv6 network
        low, high = int(low or 1), int(high or low or 65535)
        if not 1 <= low <= high <= 65535:
            raise ValueError(f'--allow {text}: no such ports')
        try:
            networks = [ipaddress.ip_network(host, strict=False)]
        except ValueError:
            if '/' in host or ':' in host:
                raise ValueError(f'--allow {text}: not a network or a host name') from None
            try:
                networks = [ipaddress.ip_network(address) for address in look_up(host)]
            except OSError as error:
                raise ValueError(f'--allow {text}: {error}') from None
        return [(network, low, high) for network in networks]

    @staticmethod
    def _unicast(address):
        return not (address.is_multicast or address.is_unspecified or address == ipaddress.IPv4Address('255.255.255.255'))

    def allows_address(self, address):
        address = plain(address)
        return self._unicast(address) and (not self.rules or any(address in network for network, _, _ in self.rules))

    def allows(self, address, port):
        address = plain(address)
        return port != 0 and self._unicast(address) and (
            not self.rules or any(address in network and low <= port <= high for network, low, high in self.rules))


def look_up(host):
    """The host's addresses, IPv4 first."""
    try:
        found = socket.getaddrinfo(host, None, type=socket.SOCK_DGRAM)
    except UnicodeError:  # a label too long or empty
        raise OSError('not a host name') from None
    # A link-local address comes with its interface (%2), which the messages have no room for.
    addresses = dict.fromkeys(ipaddress.ip_address(entry[4][0].partition('%')[0]) for entry in found)
    return sorted(addresses, key=lambda address: address.version)


class Ports:
    """The UDP sockets of one of the page's sockets. They outlive a lost WebSocket: the game server knows the player
    by the address they send from."""

    def __init__(self):
        self.sockets = {}  # by address family
        self.peers = set()  # who may answer: whoever was sent to
        self.relay = None  # the one that has them now
        self.expiry = None

    def close(self):
        for udp in self.sockets.values():
            udp.close()


class Links:
    """The ports by the page's name for them, a random one no other page can guess."""

    def __init__(self, limit):
        self.limit = limit  # of ports waiting for their page
        self.lock = threading.Lock()
        self.by_name = {}

    def take(self, name, relay):
        with self.lock:
            ports = self.by_name.get(name)
            if ports is None:
                ports = Ports()
                if name:
                    self.by_name[name] = ports
            if ports.expiry:
                ports.expiry.cancel()
                ports.expiry = None
            before, ports.relay = ports.relay, relay
        if before:  # the page came back before its old connection was missed
            try:
                before.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        return ports

    def leave(self, name, ports, relay, keep):
        with self.lock:
            if ports.relay is not relay:
                return
            ports.relay = None
            waiting = sum(other.expiry is not None for other in self.by_name.values())
            if keep and name and ports.sockets and waiting < self.limit:
                ports.expiry = threading.Timer(KEEP_SECONDS, self._expire, (name, ports))
                ports.expiry.daemon = True
                ports.expiry.start()
                return
            self.by_name.pop(name, None)
        ports.close()

    def _expire(self, name, ports):
        with self.lock:
            if ports.relay or self.by_name.get(name) is not ports:
                return
            del self.by_name[name]
        ports.close()


class Relay:
    """One WebSocket and its UDP sockets, on the connection's own thread."""

    def __init__(self, connection, destinations, links, name):
        self.connection = connection
        self.destinations = destinations
        self.reader = FrameReader()
        self.links = links
        self.name = name
        self.ports = links.take(name, self)
        self.sockets = self.ports.sockets
        self.peers = self.ports.peers
        self.refused = set()

    def run(self):
        self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.connection.settimeout(WRITE_SECONDS)
        lost = True
        try:
            lost = self._loop()
        except ProtocolError as error:
            lost = False
            self._close(error.code)
        except OSError:
            pass  # the page is gone, or takes nothing
        finally:
            self.links.leave(self.name, self.ports, self, lost)

    def _loop(self):
        """True when the connection was lost, False when the page closed it."""
        heard = pinged = time.monotonic()
        while True:
            now = time.monotonic()
            if now - heard > SILENT_SECONDS or self.ports.relay is not self:
                return True
            if now - pinged >= PING_SECONDS:
                self._send(PING, b'')
                pinged = now
            readable, _, _ = select.select([self.connection, *self.sockets.values()], [], [], PING_SECONDS / 4)
            for udp in readable:
                if udp is not self.connection:
                    self._from_game(udp)
            if self.connection in readable:
                data = self.connection.recv(65536)
                if not data:
                    return True
                heard = time.monotonic()
                for opcode, payload in self.reader.feed(data):
                    if opcode == CLOSE:
                        self._send(CLOSE, payload[:2])
                        return False
                    if opcode == PING:
                        self._send(PONG, payload)
                    elif opcode == TEXT:
                        raise ProtocolError(1003, 'text')
                    elif opcode == BINARY:
                        self._from_page(payload)

    def _send(self, opcode, payload):
        self.connection.sendall(frame(opcode, payload))

    def _close(self, code):
        try:
            self._send(CLOSE, struct.pack('!H', code))
            # Closing with bytes unread resets the connection, and the page may then never see the code.
            self.connection.shutdown(socket.SHUT_WR)
            self.connection.settimeout(1)
            for _ in range(16):
                if not self.connection.recv(65536):
                    break
        except OSError:
            pass

    def _from_page(self, message):
        kind = message[0] if message else None
        if kind == LOOKUP:
            return self._look_up(message[1:])
        size = {4: 4, 6: 16}.get(message[1]) if kind == DATAGRAM and len(message) > 1 else None
        if size is None or len(message) < 4 + size:
            raise ProtocolError(1002, 'unknown message')
        address = ipaddress.ip_address(message[2:2 + size])
        port = struct.unpack_from('!H', message, 2 + size)[0]
        if not self.destinations.allows(address, port):
            if (address, port) not in self.refused and len(self.refused) < 100:
                self.refused.add((address, port))
                print(f'refused: a datagram to {address} port {port}', flush=True)
            return
        try:
            self._socket(address.version).sendto(message[4 + size:], (str(address), port))
            self.peers.add((address, port))
        except OSError:
            pass  # unreachable or a full buffer: UDP may lose it

    def _socket(self, version):
        if version not in self.sockets:
            udp = socket.socket(socket.AF_INET if version == 4 else socket.AF_INET6, socket.SOCK_DGRAM)
            udp.setblocking(False)
            if version == 6:
                udp.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
            udp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 0x200000)  # platform/udp_socket.cpp says why
            udp.bind(('', 0))
            self.sockets[version] = udp
        return self.sockets[version]

    def _from_game(self, udp):
        for _ in range(DATAGRAMS_PER_PASS):
            try:
                data, sender = udp.recvfrom(65535)
            except BlockingIOError:
                return
            except OSError:
                continue  # an earlier datagram found no one there
            address, port = ipaddress.ip_address(sender[0].partition('%')[0]), sender[1]
            if (address, port) in self.peers:
                self._send(BINARY, bytes([DATAGRAM]) + packed(address) + struct.pack('!H', port) + data)

    def _look_up(self, name):
        try:
            host = name.decode()
        except UnicodeDecodeError:
            host = ''
        if not 0 < len(host) <= 253:
            raise ProtocolError(1002, 'not a host name')
        try:
            addresses = [address for address in look_up(host) if self.destinations.allows_address(address)]
            answer = bytes([ADDRESSES]) + b''.join(map(packed, addresses))
            if not addresses:
                answer = bytes([ERROR]) + b'the gateway does not allow this server'
        except (OSError, ValueError) as error:
            answer = bytes([ERROR]) + str(getattr(error, 'strerror', None) or error).encode()
        self._send(BINARY, answer)


class Refused(OSError):
    """An address the gateway does not fetch from."""


class Upstream(urllib.request.HTTPRedirectHandler):
    """Opens addresses on GitHub, each redirect checked before it is followed."""

    def __init__(self):
        self.opener = urllib.request.build_opener(self)

    def allows(self, url):
        # No port, no user name and nothing a second parser could read another host from.
        match = re.fullmatch(r'https://([a-z0-9.-]+)/[!-~]*', url, re.IGNORECASE)
        return match is not None and match[1].lower() in FETCH_HOSTS

    def open(self, url):
        if not self.allows(url):
            raise Refused('it fetches from GitHub alone')
        request = urllib.request.Request(url, headers={'User-Agent': 'Hailstone', 'Accept-Encoding': 'identity'})
        return self.opener.open(request, timeout=FETCH_SECONDS)

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not self.allows(newurl):
            raise Refused('the download was sent to an address it may not come from')
        return super().redirect_request(req, fp, code, msg, headers, newurl)


class Handler(http.server.SimpleHTTPRequestHandler):
    extensions_map = http.server.SimpleHTTPRequestHandler.extensions_map | {
        '.wasm': 'application/wasm', '.mjs': 'text/javascript', '.js': 'text/javascript',
        '.data': 'application/octet-stream'}

    def end_headers(self):
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        self.send_header('Cross-Origin-Resource-Policy', 'same-origin')
        self.send_header('Cache-Control', 'no-store')
        super().end_headers()

    def log_message(self, fmt, *args):
        if self.server.verbose:
            super().log_message(fmt, *args)

    def _known_host(self):
        # Another site's name can be pointed at this computer (DNS rebinding); its page would then be "the same origin".
        host = re.fullmatch(r'(\[[^\]]+\]|[^:]*)(:\d+)?', self.headers.get('Host', ''))
        if host and host[1].lower() in self.server.host_names:
            return True
        self.send_error(403, 'Unknown host name')
        return False

    def do_HEAD(self):
        if self._known_host():
            super().do_HEAD()

    def do_GET(self):
        if not self._known_host():
            return
        if self.path.partition('?')[0] == '/udp':
            self._gateway()
        elif self.path.partition('?')[0] == '/fetch':
            self._fetch()
        else:
            super().do_GET()

    def _fetch(self):
        """An add-on's file from GitHub, for the page: GitHub's release files are closed to other sites' pages."""
        self.close_connection = True
        # Another site cannot send this header here, nor can a link or a frame: what is fetched never opens as a page.
        if self.headers.get('X-Hailstone-Fetch') != '1':
            return self.send_error(403, 'Only the page served here may fetch')
        url = urllib.parse.parse_qs(self.path.partition('?')[2]).get('url', [''])[0]
        if not self.server.fetches.acquire(blocking=False):
            return self._answer(0, b'the gateway has too many downloads under way')
        try:
            with self.server.upstream.open(url) as answer:
                length = answer.headers.get('Content-Length')
                if length is not None and int(length) > FETCH_BYTES:
                    return self._answer(0, b'the file is too large')
                self._pass_on(answer, length)
        except urllib.error.HTTPError as error:
            error.close()
            self._answer(error.code, b'')
        except (OSError, http.client.HTTPException, ValueError) as error:
            self._answer(0, f'the gateway cannot fetch it: {getattr(error, "reason", None) or error}'.encode())
        finally:
            self.server.fetches.release()

    def _answer(self, status, body):
        """There is no file: GitHub's status, or 0 and why there is none."""
        self._head(502, status, '', str(len(body)))
        self.wfile.write(body)

    def _head(self, code, status, url, length):
        self.protocol_version = 'HTTP/1.1'  # for the chunks of a file whose length is not known
        self.send_response(code)
        self.send_header('X-Hailstone-Status', str(status))
        self.send_header('X-Hailstone-Url', url)
        self.send_header('Content-Type', 'application/octet-stream')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Connection', 'close')
        self.send_header(*(('Transfer-Encoding', 'chunked') if length is None else ('Content-Length', length)))
        self.end_headers()

    def _pass_on(self, answer, length):
        """The body as it comes. One that ends early ends early for the page too: short of its length or last chunk."""
        self._head(200, answer.status, answer.url, length)
        sent = 0
        try:
            while data := answer.read1(65536):
                sent += len(data)
                if sent > FETCH_BYTES:
                    return
                self.wfile.write(data if length is not None else b'%x\r\n%s\r\n' % (len(data), data))
            if length is None:
                self.wfile.write(b'0\r\n\r\n')
        except (OSError, http.client.HTTPException):
            pass

    def _gateway(self):
        self.close_connection = True
        key = self.headers.get('Sec-WebSocket-Key', '')
        if self.headers.get('Upgrade', '').lower() != 'websocket' or not key:
            return self.send_error(400, 'WebSocket only')
        if self.headers.get('Sec-WebSocket-Version') != '13':
            self.send_response(426)
            self.send_header('Sec-WebSocket-Version', '13')
            return self.end_headers()
        # Any site's page may open a WebSocket to this computer; only the page served here may use this one.
        if self.headers.get('Origin', '').partition('://')[2].lower() != self.headers['Host'].lower():
            return self.send_error(403, 'Another site')
        offered = self.headers.get('Sec-WebSocket-Protocol', '')
        name = offered if re.fullmatch(r'hailstone-[0-9a-f]{32}', offered) else ''
        if not self.server.places.acquire(blocking=False):
            return self.send_error(503, 'Too many connections')
        try:
            accept = base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest())
            self.connection.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                                    b'Sec-WebSocket-Accept: ' + accept + b'\r\n' +
                                    (f'Sec-WebSocket-Protocol: {name}\r\n' if name else '').encode() + b'\r\n')
            Relay(self.connection, self.server.destinations, self.server.links, name).run()
        finally:
            self.server.places.release()


class Server(http.server.ThreadingHTTPServer):
    def server_bind(self):
        # HTTPServer's looks its own name up, which can take seconds; nothing here uses it.
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1) if sys.platform != 'win32' else None
        self.socket.bind(self.server_address)
        self.server_address = self.socket.getsockname()
        self.server_name, self.server_port = self.server_address[:2]


def make_server(directory, bind, port, *, allow, host_names, max_connections, verbose):
    address = ipaddress.ip_address(bind)
    if not allow and not address.is_loopback:
        raise ValueError('With --bind other than this computer alone, --allow must name the game servers: '
                         'without it anyone who reaches this port could send UDP anywhere through it.')
    kind = type('Server', (Server,), {'address_family': socket.AF_INET if address.version == 4 else socket.AF_INET6})
    destinations = Destinations(allow)
    server = kind((bind, port), functools.partial(Handler, directory=directory))
    own = bind if address.version == 4 else f'[{bind}]'
    server.host_names = {'localhost', '127.0.0.1', '[::1]', own, *(name.lower() for name in host_names)}
    server.destinations = destinations
    server.links = Links(max_connections)
    server.places = threading.BoundedSemaphore(max_connections)
    server.upstream = Upstream()
    server.fetches = threading.BoundedSemaphore(FETCHES)
    server.verbose = verbose
    return server


def main():
    parser = argparse.ArgumentParser(description='Serve the browser build, relay its UDP and fetch its add-ons (docs/web.md)')
    parser.add_argument('dir', help='directory to serve')
    parser.add_argument('--port', type=int, default=8767, help='port (default 8767)')
    parser.add_argument('--bind', default='127.0.0.1', help='address to listen on (default 127.0.0.1: this computer)')
    parser.add_argument('--host-name', action='append', default=[], help="a name the page is reached by (repeatable)")
    parser.add_argument('--allow', action='append', default=[], metavar='HOST|NETWORK[:PORT[-PORT]]',
                        help='game servers UDP may go to (repeatable; default: any, only with a loopback --bind)')
    parser.add_argument('--max-connections', type=int, default=64, help='WebSockets at once (default 64)')
    parser.add_argument('--verbose', action='store_true', help='print the request log')
    args = parser.parse_args()
    try:
        server = make_server(args.dir, args.bind, args.port, allow=args.allow, host_names=args.host_name,
                             max_connections=args.max_connections, verbose=args.verbose)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
    host = f'[{args.bind}]' if ':' in args.bind else args.bind
    print(f'Serving on http://{host}:{server.server_port}/', flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
